"""Compile and verify real player/enemy/wall masks in an isolated E: fixture."""
from pathlib import Path
import json
import subprocess
import xml.etree.ElementTree as ET
from PIL import Image
from verify_gmx_masks import verify

BASE = Path(__file__).resolve().parent
SOURCE = Path(__import__('os').environ['GMX_DIR'])
OUTPUT = BASE / 'mask-real-check'
NAMES = ('sprMask','sprBodyMask','sprPWalkUnarmed','sprEWalkUnarmed',
         'sprPAttackPunch','sprEBackBlunt','sprPBackBlunt','sprEGetUp',
         'sprWallSoftH','sprESubwayWalk','splBullet','sprMasks')


def main():
    OUTPUT.mkdir(exist_ok=True)
    project = ET.Element('assets')
    group = ET.SubElement(project,'sprites')
    for name in NAMES:
        path = SOURCE / 'sprites' / name
        assert path.with_suffix('.sprite.gmx').is_file(), path
        ET.SubElement(group,'sprite').text = path.as_posix()
    group = ET.SubElement(project,'rooms')
    ET.SubElement(group,'room').text = 'rooms/rmTrainstationDownstairs'
    (OUTPUT/'rooms').mkdir(exist_ok=True)
    (OUTPUT/'rooms/rmTrainstationDownstairs.room.gmx').write_text('<room><width>32</width><height>32</height><speed>60</speed><instances/><tiles/></room>')
    ET.ElementTree(project).write(OUTPUT/'test.project.gmx')
    Image.new('RGBA',(1,1)).save(OUTPUT/'page.png')
    (OUTPUT/'atlas.json').write_text(json.dumps(dict(Pages=['page.png'],Sprites={},Tiles={})))
    subprocess.run(['dotnet',str(BASE/'gmx-compiler/bin/Release/net8.0/MetroGmx.dll'),str(OUTPUT/'test.project.gmx'),str(OUTPUT/'atlas.json'),str(OUTPUT/'out.win')],check=True)
    verify(OUTPUT/'out.win',OUTPUT/'test.project.gmx')


if __name__ == '__main__':
    main()
