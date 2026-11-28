"""Package the Metro downstairs room's tiles and one sprite frame from a local GMX tree."""

from io import BytesIO
from pathlib import Path
from xml.etree import ElementTree
import argparse

from PIL import Image

from make_fixture import Scene, build_wad


ROOM = "rmTrainstationDownstairs"
SPRITE = "sprPWalkUnarmed"
ATLAS_SIZE = 128


def read_asset(gmx, folder, name, kind, image_tag):
    directory = gmx / folder
    asset = ElementTree.parse(directory / f"{name}.{kind}.gmx").getroot()
    relative = asset.findtext(image_tag).replace("\\", "/")
    with Image.open(directory / relative) as image:
        return asset, image.convert("RGBA")


def pack_atlas(images):
    atlas = Image.new("RGBA", (ATLAS_SIZE, ATLAS_SIZE))
    items = []
    x = y = row_height = 0
    for image in images:
        width, height = image.size
        if x + width > ATLAS_SIZE:
            x, y, row_height = 0, y + row_height, 0
        if width > ATLAS_SIZE or y + height > ATLAS_SIZE:
            raise ValueError(f"Assets do not fit the {ATLAS_SIZE}×{ATLAS_SIZE} atlas")
        atlas.paste(image, (x, y))
        items.append((x, y, width, height))
        x += width
        row_height = max(row_height, height)
    png = BytesIO()
    atlas.save(png, "PNG")
    return tuple(items), png.getvalue()


def read_scene(gmx):
    room = ElementTree.parse(gmx / "rooms" / f"{ROOM}.room.gmx").getroot()
    sprite, frame = read_asset(gmx, "sprites", SPRITE, "sprite", "frames/frame[@index='0']")
    images = [frame]
    sources = {}
    backgrounds = {}
    tiles = []
    for tile in room.findall("tiles/tile"):
        bg = tile.attrib["bgName"]
        x, y, width, height = (int(tile.attrib[key]) for key in ("xo", "yo", "w", "h"))
        rect = (bg, x, y, width, height)
        if rect not in backgrounds:
            if bg not in sources:
                _, sources[bg] = read_asset(gmx, "background", bg, "background", "data")
            source = sources[bg]
            if not (0 <= x < x + width <= source.width and 0 <= y < y + height <= source.height):
                raise ValueError(f"Tile outside source image: {rect}")
            backgrounds[rect] = len(backgrounds)
            images.append(source.crop((x, y, x + width, y + height)))
        # The new background contains just the original source rectangle.
        tile_x, tile_y, depth, instance_id = (int(tile.attrib[k]) for k in ("x", "y", "depth", "id"))
        scale_x, scale_y = (float(tile.attrib[k]) for k in ("scaleX", "scaleY"))
        color = int(tile.attrib["colour"])
        tiles.append((tile_x, tile_y, backgrounds[rect], 0, 0, width, height,
                      depth, instance_id, scale_x, scale_y, color))

    items, png = pack_atlas(images)
    return Scene(
        title="Butterscotch Metro",
        room=ROOM,
        size=(int(room.findtext("width")), int(room.findtext("height"))),
        color=int(room.findtext("colour")),
        sprite=SPRITE,
        origin=(int(sprite.findtext("xorig")), int(sprite.findtext("yorigin"))),
        spawn=(320, 224),
        png=png,
        items=items,
        backgrounds=tuple(f"{bg}_{x}_{y}_{w}_{h}" for bg, x, y, w, h in backgrounds),
        tiles=tuple(tiles),
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gmx", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    scene = read_scene(args.gmx)
    args.output.write_bytes(build_wad(scene))
    print(f"{scene.room} {scene.size[0]}x{scene.size[1]}: "
          f"{len(scene.tiles)} tiles, {len(scene.backgrounds)} tile regions, {ATLAS_SIZE}x{ATLAS_SIZE} atlas")
