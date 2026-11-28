"""Assemble one original WAD 16 room, one sprite and four GML key events."""

from collections import defaultdict
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from struct import pack, pack_into
import argparse
import zlib


class Wad:
    def __init__(self):
        self.data = bytearray(b"FORM\0\0\0\0")
        self.labels = {}
        self.pointers = []

    def emit(self, data):
        self.data.extend(data)

    def words(self, *values):
        self.emit(pack(f"<{len(values)}I", *(value & 0xFFFFFFFF for value in values)))

    def mark(self, name):
        assert name not in self.labels
        self.labels[name] = len(self.data)

    def pointer(self, label, *, relative=False, add=0):
        offset = len(self.data)
        self.pointers.append((offset, label, add - offset if relative else add))
        self.words(0)

    def pointer_list(self, *labels):
        self.words(len(labels))
        for label in labels:
            self.pointer(label)

    def string(self, value):
        self.pointer(("string", value), add=4)

    @contextmanager
    def chunk(self, name):
        self.emit(name.encode("ascii"))
        start = len(self.data)
        self.words(0)
        yield
        pack_into("<I", self.data, start, len(self.data) - start - 4)

    def finish(self):
        for offset, label, add in self.pointers:
            pack_into("<I", self.data, offset, (self.labels[label] + add) & 0xFFFFFFFF)
        pack_into("<I", self.data, 4, len(self.data) - 8)
        return self.data


def make_sprite_png():
    def png_chunk(tag, payload):
        return pack(">I", len(payload)) + tag + payload + pack(">I", zlib.crc32(tag + payload))

    def pixel(x, y):
        if abs(x - 15) + abs(y - 15) > 17:
            return (0, 0, 0, 0)
        if abs(x - 15) + abs(y - 15) > 14:
            return (60, 161, 162, 255)
        if 13 <= x <= 19 and 8 <= y <= 17:
            return (250, 225, 138, 255)
        return (120, 241, 208, 255)

    rows = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(32)) for y in range(32))
    return (b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", pack(">IIBBBBB", 32, 32, 8, 6, 0, 0, 0))
            + png_chunk(b"IDAT", zlib.compress(rows))
            + png_chunk(b"IEND", b""))


@dataclass(frozen=True)
class Scene:
    title: str
    room: str
    size: tuple[int, int]
    color: int
    sprite: str
    origin: tuple[int, int]
    spawn: tuple[int, int]
    png: bytes
    # Each item is a rectangle (x, y, width, height) in the shared atlas.
    items: tuple
    backgrounds: tuple = ()
    tiles: tuple = ()


def build_wad(scene=None):
    if scene is None:
        scene = Scene("Butterscotch PSP Demo", "rm_demo", (480, 272), 0x39241A,
                      "spr_cursor", (16, 16), (240, 136), make_sprite_png(),
                      ((0, 0, 32, 32),))
    wad = Wad()
    title, room, obj, sprite = scene.title, scene.room, "obj_cursor", scene.sprite
    room_width, room_height = scene.size
    _, _, sprite_width, sprite_height = scene.items[0]
    # Each held key moves one axis by two room pixels inside a 16-pixel inset.
    directions = ((37, "x", 16, -2), (38, "y", 16, -2),
                  (39, "x", room_width - 16, 2), (40, "y", room_height - 16, 2))
    code_names = [f"gml_Object_{obj}_Keyboard_{key}" for key, *_ in directions]
    strings = (title, room, obj, sprite, "x", "y", *code_names, *scene.backgrounds)

    with wad.chunk("GEN8"):
        wad.emit(bytes((1, 16, 0, 0)))
        wad.string(title)
        wad.string(title)
        wad.words(100001, 0, 1)
        wad.emit(bytes(16))
        wad.string(title)
        wad.words(1, 4, 0, 1804, 480, 272, 0, 0)
        wad.emit(bytes(24))  # License MD5 and timestamp
        wad.string(title)
        wad.emit(bytes(16))  # Active targets and function classifications
        wad.words(0, 0, 1, 0)  # Steam app, debugger port, room order [0]

    with wad.chunk("SPRT"):
        wad.pointer_list("sprite")
        wad.mark("sprite")
        wad.string(sprite)
        wad.words(sprite_width, sprite_height, 0, sprite_width - 1, sprite_height - 1,
                  0, 1, 0, 1, 0, 0, *scene.origin)
        wad.pointer_list(("page_item", 0))
        wad.words(0)  # Precise masks

    if scene.backgrounds:
        with wad.chunk("BGND"):
            wad.pointer_list(*(("background", i) for i in range(len(scene.backgrounds))))
            for i, name in enumerate(scene.backgrounds):
                wad.mark(("background", i))
                wad.string(name)
                wad.words(1, 0, 1)
                wad.pointer(("page_item", i + 1))

    with wad.chunk("OBJT"):
        wad.pointer_list("object")
        wad.mark("object")
        wad.string(obj)
        wad.words(0, 1, 0, 0, 0, -1, -1, *([0] * 12))
        # Keyboard is event type 5. The preceding types share an empty list.
        wad.pointer_list(*(["no_events"] * 5), "keyboard")
        wad.mark("no_events")
        wad.words(0)
        wad.mark("keyboard")
        wad.pointer_list(*(f"key_{key}" for key, *_ in directions))
        for code_id, (key, *_) in enumerate(directions):
            wad.mark(f"key_{key}")
            wad.words(key)
            wad.pointer_list(f"action_{key}")
            wad.mark(f"action_{key}")
            wad.words(1, 603, 7, 0, 0, 1, 2, 0, code_id, 0, -1, 0, 0, 0)

    with wad.chunk("ROOM"):
        wad.pointer_list("room")
        wad.mark("room")
        wad.string(room)
        wad.string(title)
        wad.words(room_width, room_height, 60, 0, scene.color, 1, -1, 0)
        wad.pointer("no_room_items")  # Backgrounds
        wad.pointer("no_room_items")  # Views
        wad.pointer("room_objects")
        wad.pointer("room_tiles" if scene.tiles else "no_room_items")
        wad.words(*([0] * 8))  # Room physics
        wad.mark("no_room_items")
        wad.words(0)
        wad.mark("room_objects")
        wad.pointer_list("instance")
        wad.mark("instance")
        wad.words(*scene.spawn, 0, 100000, -1)
        wad.emit(pack("<ffIfi", 1.0, 1.0, 0xFFFFFFFF, 0.0, -1))
        if scene.tiles:
            wad.mark("room_tiles")
            wad.pointer_list(*(("tile", i) for i in range(len(scene.tiles))))
            for i, tile in enumerate(scene.tiles):
                wad.mark(("tile", i))
                wad.emit(pack("<iiiiiIIiIffI", *tile))

    with wad.chunk("TPAG"):
        wad.pointer_list(*(("page_item", i) for i in range(len(scene.items))))
        for i, (x, y, width, height) in enumerate(scene.items):
            wad.mark(("page_item", i))
            wad.emit(pack("<11H", x, y, width, height, 0, 0, width, height, width, height, 0))
            wad.emit(bytes(2))

    refs = defaultdict(list)
    with wad.chunk("CODE"):
        wad.pointer_list(*(f"entry_{key}" for key, *_ in directions))
        for (key, *_), name in zip(directions, code_names):
            wad.mark(f"entry_{key}")
            wad.string(name)
            wad.words(12 * 4, 0)  # Length and two uint16 counts
            wad.pointer(f"code_{key}", relative=True)
            wad.words(0)
        for key, axis, limit, step in directions:
            wad.mark(f"code_{key}")
            refs[axis].append(len(wad.data))
            wad.words(0xC005FFFF, 0, 0x840F0000 | limit)  # push.v self, push.i16 limit
            compare = 2 if step < 0 else 5               # <= or >=
            wad.words(0x15250000 | (compare << 8), 0xB7000007)  # cmp, bt exit
            refs[axis].append(len(wad.data))
            wad.words(0xC005FFFF, 0, 0x840F0000 | (step & 0xFFFF), 0x0C550000)
            refs[axis].append(len(wad.data))
            wad.words(0x4555FFFF, 0, 0x9D000000)  # pop.v self, exit
            assert len(wad.data) - wad.labels[f"code_{key}"] == 12 * 4

    with wad.chunk("VARI"):
        wad.words(0, 0, 0)
        for axis in ("x", "y"):
            sites = refs[axis]
            wad.string(axis)
            wad.words(-6, -6, len(sites), sites[0])
            for idx, site in enumerate(sites):
                delta = sites[idx + 1] - site if idx + 1 < len(sites) else 0
                pack_into("<I", wad.data, site + 4, 0xA0000000 | delta)

    with wad.chunk("STRG"):
        wad.pointer_list(*(("string", name) for name in strings))
        for name in strings:
            wad.mark(("string", name))
            wad.words(len(name))
            wad.emit(name.encode("ascii") + b"\0")

    with wad.chunk("TXTR"):
        wad.pointer_list("texture")
        wad.mark("texture")
        wad.words(0)
        wad.pointer("png")
        wad.mark("png")
        wad.emit(scene.png)

    return wad.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_bytes(build_wad())
