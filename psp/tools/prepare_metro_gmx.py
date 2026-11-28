"""Prepare a local GMS 1.4 project that boots directly into Metro."""

from argparse import ArgumentParser
from copy import deepcopy
from pathlib import Path
import re
from shutil import copytree
from xml.etree import ElementTree as ET


PROJECT = "HotlineMiami.project.gmx"
ROOM = "rmTrainstationDownstairs"
BOOTSTRAP = "objMetroBootstrap"

BOOTSTRAP_CREATE = """
if variable_global_exists("metro_initialized") {
    if global.grid >= 0 mp_grid_destroy(global.grid);
    ds_list_destroy(global.bonuslist);
}
global.metro_initialized = true;
global.metro_complete = false;
global.grid = -1;
global.bonuslist = ds_list_create();
global.xbox = 0;
global.controller = 0;
global.upkey = "W";
global.downkey = "S";
global.leftkey = "A";
global.rightkey = "D";
global.restartkey = "R";
global.maskindex = 0;
global.maskon = 1;
global.paused = 0;
global.done = 0;
global.loaded = 0;
global.steamon = 0;
global.alienware = 0;
global.blood = 1;
global.surfaces = 0;
global.surfacesprites = 0;
global.surf2 = -1;
global.surf3 = -1;
global.comboflash = 0;
global.myscore = 0;
global.boldscore = 0;
global.kills = 0;
global.combo = 0;
global.combotime = 0;
global.bonustime = 0;
global.killx = 0;
global.killy = 0;
global.killscore = 0;
global.shake = 0;
global.dir = 0;
global.mousex = 352;
global.mousey = 224;
global.executionx = 320;
global.executiony = 224;
global.enemy = noone;
global.sequence = rmSequence1;
global.level = rmTrainstationDownstairs;
"""

# The room's UI object couples input and retry to desktop DLLs and
# game_save/game_load. Keep its instance and fields used by the original actors.
EFFECTOR_CREATE = """
action = 0;
fade = 0;
next = 0;
nextroom = room;
"""
EFFECTOR_ROOM_START = """
scrInitPathFinding();
"""
EFFECTOR_STEP = """
global.mousex = mouse_x;
global.mousey = mouse_y;
if instance_exists(global.enemy) {
    global.mousex = global.enemy.x;
    global.mousey = global.enemy.y;
} else {
    global.enemy = noone;
}
if !instance_exists(objPlayer) and keyboard_check_pressed(ord(global.restartkey)) {
    room_restart();
}
"""


def write_xml(tree, path):
    tree.write(path, encoding="utf-8", xml_declaration=True)


def object_tree(root, name):
    path = root / "objects" / f"{name}.object.gmx"
    return ET.parse(path), path


def events(tree):
    return tree.getroot().find("events")


def event(tree, event_type, *, subtype="0", target=None):
    key = "ename" if target is not None else "enumb"
    value = target if target is not None else subtype
    return events(tree).find(f"event[@eventtype='{event_type}'][@{key}='{value}']")


def code_string(node):
    return node.find("./action/arguments/argument/string")


def add_event(tree, template, event_type, code, *, subtype="0"):
    node = deepcopy(template)
    node.attrib.clear()
    node.set("eventtype", event_type)
    node.set("enumb", subtype)
    code_string(node).text = code.strip()
    events(tree).append(node)


def empty_events(tree):
    events(tree).clear()


def add_instance(parent, name, x, y, instance_name, code=""):
    return ET.SubElement(parent, "instance", {
        "objName": name,
        "x": str(x),
        "y": str(y),
        "name": instance_name,
        "locked": "0",
        "code": code,
        "scaleX": "1",
        "scaleY": "1",
        "colour": "4294967295",
        "rotation": "0",
    })


def patch_room(output):
    path = output / "rooms" / f"{ROOM}.room.gmx"
    tree = ET.parse(path)
    room = tree.getroot()
    # A retry constructs the original enemy and obstacle placements again.
    room.find("persistent").text = "0"
    instances = room.find("instances")
    boot = add_instance(instances, BOOTSTRAP, 0, 0, "inst_F6B00001")
    instances.remove(boot)
    instances.insert(0, boot)
    add_instance(instances, "objPlayerMouse", 320, 224, "inst_F6B00002")
    write_xml(tree, path)


def patch_project(output):
    path = output / PROJECT
    tree = ET.parse(path)
    room_manifest = tree.getroot().find("rooms")
    for group in room_manifest.iter("rooms"):
        for room in list(group.findall("room")):
            if room.text.replace("\\", "/").rsplit("/", 1)[-1] == ROOM:
                group.remove(room)
    room = ET.Element("room")
    room.text = f"rooms\\{ROOM}"
    room_manifest.insert(0, room)
    ET.SubElement(tree.getroot().find("objects"), "object").text = f"objects\\{BOOTSTRAP}"
    data = tree.getroot().find("datafiles")
    data.clear()
    data.attrib.update({"number": "0", "name": "datafiles"})
    write_xml(tree, path)


def patch_objects(output):
    effector, path = object_tree(output, "objEffector")
    template = deepcopy(event(effector, "0"))
    empty_events(effector)
    effector.getroot().find("parentName").text = "<undefined>"
    effector.getroot().find("visible").text = "0"
    add_event(effector, template, "0", EFFECTOR_CREATE)
    add_event(effector, template, "7", EFFECTOR_ROOM_START, subtype="4")
    add_event(effector, template, "3", EFFECTOR_STEP)
    write_xml(effector, path)

    bootstrap = deepcopy(effector)
    empty_events(bootstrap)
    bootstrap.getroot().find("spriteName").text = "<undefined>"
    add_event(bootstrap, template, "0", BOOTSTRAP_CREATE)
    write_xml(bootstrap, output / "objects" / f"{BOOTSTRAP}.object.gmx")

    player, path = object_tree(output, "objPlayerMouse")
    # No carried player can encounter Create in this single-room test.
    create = code_string(event(player, "0"))
    old = 'if !variable_local_exists("clear") clear = 0'
    if old not in create.text:
        raise ValueError("Player Create event has changed")
    create.text = create.text.replace(old, "clear = 0")
    write_xml(player, path)

    transition, path = object_tree(output, "objTransitioner")
    collision = code_string(event(transition, "4", target="objPlayer"))
    # Keep the original enemy-clear Step and collision condition. The original
    # stairs lead to the room above Metro, outside the standalone test.
    old = "if solid=1 exit"
    if old not in collision.text:
        raise ValueError("Transitioner collision event has changed")
    collision.text = collision.text.replace(
        old,
        old + "\nif room = rmTrainstationDownstairs {\n"
        "    global.metro_complete = true;\n"
        "    exit;\n"
        "}",
        1,
    )
    write_xml(transition, path)

    gore, path = object_tree(output, "objGoreSurface")
    pre_draw = code_string(event(gore, "8", subtype="76"))
    # The PSP batch draws the individual ground effects directly.
    pre_draw.text = "if !global.surfaces exit;\n" + pre_draw.text
    write_xml(gore, path)


def patch_pathfinding(output):
    path = output / "scripts" / "scrInitPathFinding.gml"
    code = path.read_text(encoding="utf-8-sig")
    rectangle = "mp_grid_add_rectangle(global.grid,bbox_left,bbox_top,bbox_right,bbox_bottom)"
    # Butterscotch has mp_grid_add_rectangle. The solids exercised by Metro
    # use rectangular masks, so mark their bounds on the same original grid.
    code, solid_types = re.subn(
        r"(?m)^mp_grid_add_instances\(global\.grid,(\w+),1\)$",
        rf"with \1 {rectangle}",
        code,
    )
    code, doors = re.subn(r"mp_grid_add_instances\(global\.grid,id,1\)", rectangle, code)
    if not solid_types or doors != 4:
        raise ValueError("Pathfinding setup has changed")
    path.write_text(code, encoding="utf-8")


def prepare(source, output):
    source = source.resolve(strict=True)
    output = output.resolve()
    if source in output.parents or source == output:
        raise ValueError("Output must be outside the original GMX tree")
    if not (source / PROJECT).is_file():
        raise ValueError(f"Missing project file in {source}")

    def skip_datafiles(path, names):
        return {"datafiles"} if Path(path) == source and "datafiles" in names else set()

    copytree(source, output, ignore=skip_datafiles)
    patch_room(output)
    patch_project(output)
    patch_objects(output)
    patch_pathfinding(output)
    return output / PROJECT


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("gmx", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    print(prepare(args.gmx, args.output))
