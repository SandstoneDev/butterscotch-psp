"""Pack GMX sprite frames and the selected Metro tiles into PSP-sized PNG pages."""

from dataclasses import dataclass, field
from pathlib import Path
from xml.etree import ElementTree
import argparse
import json

from PIL import Image

from make_metro import ROOM, read_scene

PAGE_SIZE = 512

# These are the weapon variants used by Metro's melee enemies and the player
# after a pickup. Keep their state changes on the same small set of pages.
MELEE_WEAPONS = ("Bat", "Club", "Knife", "Pipe")
MELEE_SPRITE_PREFIXES = ("sprEWalk", "sprEAttack", "sprESearch", "sprPWalk", "sprPAttack")
METRO_EFFECT_PREFIXES = (
    "sprAim", "sprArrow", "sprBlood", "sprBullet", "sprEGetUp", "sprESubway",
    "sprGore", "sprLegs", "sprMaskDrop", "sprThrowWeapons", "sprWallSoft",
    "sprWeapon", "sprWindow",
)
METRO_COMBAT_SPRITES = {
    "sprBriefcase", "sprEBackBashed", "sprEBackBlunt", "sprEBackCracked",
    "sprEBackCut", "sprEBackKicked", "sprEDeadLean", "sprEDeadWall",
    "sprEFrontBlunt", "sprEGiveUp", "sprEHeadStomp", "sprELegs", "sprEPickup",
    "sprEWalkUnarmed", "sprMasks", "sprPAttackPunch", "sprPBackBlunt",
    "sprPBackCut", "sprPBackMachinegun", "sprPBackShotgun", "sprPBashKill",
    "sprPBatKill", "sprPClubKill", "sprPFrontBlunt", "sprPKnifeKill",
    "sprPPipeKill", "sprPWalkThrow", "sprPWalkUnarmed",
}


def region(page, x, y, width, height, offset_x=0, offset_y=0):
    return dict(Page=page, X=x, Y=y, W=width, H=height, OffsetX=offset_x, OffsetY=offset_y)


@dataclass
class Frame:
    sprite: str
    index: int
    image: Image.Image
    offset_x: int
    offset_y: int


@dataclass
class Shelf:
    y: int
    height: int
    x: int = 0


@dataclass
class Page:
    shelves: list[Shelf] = field(default_factory=list)
    frames: list[tuple[Frame, int, int]] = field(default_factory=list)
    width: int = 0
    height: int = 0

    def place(self, frame):
        width, height = frame.image.size
        shelf = next((s for s in self.shelves if height <= s.height and s.x + width <= PAGE_SIZE), None)
        if shelf is None:
            if self.height + height > PAGE_SIZE:
                return False
            shelf = Shelf(self.height, height)
            self.shelves.append(shelf)
            self.height += height
        self.frames.append((frame, shelf.x, shelf.y))
        shelf.x += width
        self.width = max(self.width, shelf.x)
        return True

    def save(self, output, pages, sprites):
        # Keep the real dimensions small on GE-compatible power-of-two tails.
        width = max(4, 1 << (self.width - 1).bit_length())
        height = 1 << (self.height - 1).bit_length()
        image = Image.new("RGBA", (width, height))
        for frame, x, y in self.frames:
            image.paste(frame.image, (x, y))
            sprites[frame.sprite][frame.index] = region(
                len(pages), x, y, *frame.image.size, frame.offset_x, frame.offset_y
            )
        name = f"sprites-{len(pages):02}.png"
        image.save(output / name, "PNG", compress_level=1)
        pages.append(name)
        return width * height * 4


def save_group(frames, output, pages, sprites):
    group_pages = []
    # Height ordering lets short frames use the unused width on existing shelves.
    for frame in sorted(frames, key=lambda f: (-f.image.height, -f.image.width)):
        for page in group_pages:
            if page.place(frame):
                break
        else:
            page = Page()
            page.place(frame)
            group_pages.append(page)
    bytes_used = sum(page.save(output, pages, sprites) for page in group_pages)
    return len(group_pages), bytes_used


def pack(project, output, tiles_only=False):
    gmx = project.parent
    room = ElementTree.parse(gmx / "rooms" / f"{ROOM}.room.gmx").getroot()
    names = {item.attrib["objName"] for item in room.findall("instances/instance")}
    priority = {"sprMask", "sprBodyMask"}
    for name in names:
        obj = ElementTree.parse(gmx / "objects" / f"{name}.object.gmx").getroot()
        priority.update((obj.findtext("spriteName"), obj.findtext("maskName")))

    output.mkdir(parents=True, exist_ok=True)
    scene = read_scene(gmx)
    (output / "tiles.png").write_bytes(scene.png)
    pages = ["tiles.png"]
    tiles = {name: region(0, *item) for name, item in zip(scene.backgrounds, scene.items[1:])}
    sprites = {}
    room_frames, other_frames = [], []
    room_sprites = priority | METRO_COMBAT_SPRITES | {
        prefix + weapon for prefix in MELEE_SPRITE_PREFIXES for weapon in MELEE_WEAPONS
    }

    folders = ElementTree.parse(project).getroot()
    sprite_paths = [node.text.replace("\\", "/") for node in folders.iter("sprite")
                    if node.text and node.text.startswith(("sprites\\", "sprites/"))]
    if tiles_only:
        sprite_paths = []
    for relative in sorted(sprite_paths):
        name = Path(relative).name
        sprite = ElementTree.parse(gmx / f"{relative}.sprite.gmx").getroot()
        frame_regions = []
        for node in sprite.findall("frames/frame"):
            frame_path = gmx / "sprites" / node.text.replace("\\", "/")
            if frame_path.stat().st_size == 0 and name not in priority:
                print(f"Empty source frame: {frame_path.name}")
                frame = Image.new("RGBA", (1, 1))
            else:
                with Image.open(frame_path) as raw:
                    frame = raw.convert("RGBA")
            bounds = frame.getchannel("A").getbbox()
            offset_x, offset_y = bounds[:2] if bounds else (0, 0)
            image = frame.crop(bounds) if bounds else Image.new("RGBA", (1, 1))
            width, height = image.size
            if width > PAGE_SIZE or height > PAGE_SIZE:
                print(f"Frame exceeds PSP texture limit: {frame_path.name} ({width}x{height})")
                break
            frame_regions.append(Frame(name, len(frame_regions), image, offset_x, offset_y))
        else:
            sprites[name] = [None] * len(frame_regions)
            group = room_frames if name in room_sprites or name.startswith(METRO_EFFECT_PREFIXES) else other_frames
            group.extend(frame_regions)
    room_page_count, room_bytes = save_group(room_frames, output, pages, sprites)
    save_group(other_frames, output, pages, sprites)
    (output / "atlas.json").write_text(
        json.dumps(dict(Pages=pages, Sprites=sprites, Tiles=tiles)), encoding="utf-8"
    )
    print(f"Metro group: {len(room_frames)} sprite frames on {room_page_count} pages "
          f"({room_bytes} RGBA bytes, plus the tile page)")
    print(f"{len(sprites)} sprites on {len(pages)} texture pages")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--tiles-only", action="store_true", help="Check code compilation without sprite payloads")
    args = parser.parse_args()
    pack(args.project, args.output, args.tiles_only)
