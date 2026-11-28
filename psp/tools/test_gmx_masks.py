"""Exercise the real GMX compiler and inspect emitted GMS1 sprite mask bytes.

Run with Python/Pillow: python test_gmx_masks.py [MetroGmx.dll]
The fixture catches missing masks, union/per-frame confusion, alpha-threshold,
manual clipping, row padding/bit order, and omitted visual-frame index loss.
"""
from pathlib import Path
from tempfile import TemporaryDirectory
import struct
import subprocess
import sys
import json
import xml.etree.ElementTree as ET
from PIL import Image

BASE = Path(__file__).resolve().parent
COMPILER = Path(sys.argv[1]) if len(sys.argv) > 1 else BASE / 'gmx-compiler/bin/Release/net8.0/MetroGmx.dll'


def sprites(path):
    raw = path.read_bytes()
    u32 = lambda p: struct.unpack_from('<I', raw, p)[0]
    pos = 8
    while raw[pos:pos+4] != b'SPRT':
        pos += 8 + u32(pos+4)
    result = {}
    for i in range(u32(pos+8)):
        p = u32(pos+12+4*i)
        namep = u32(p)
        name = raw[namep:raw.index(0, namep)].decode()
        w, h = u32(p+4), u32(p+8)
        shape = u32(p+44)
        count = u32(p+56)
        masks = p + 60 + 4*count
        size = ((w+7)//8)*h
        data = [raw[masks+4+j*size:masks+4+(j+1)*size] for j in range(u32(masks))]
        result[name] = (shape, count, data)
    return result


def main():
    with TemporaryDirectory(prefix='mask-fixture-', dir=BASE) as tmp:
        root = Path(tmp)
        for d in ('sprites/images', 'rooms'):
            (root/d).mkdir(parents=True)
        # Width nine crosses a packed-byte boundary. Alpha=80 is excluded at
        # tolerance 80, alpha=81 included; RGB of transparent pixels is ignored.
        a = Image.new('RGBA', (9, 3), (255, 0, 0, 0))
        for x, y, alpha in [(0,0,255), (8,0,255), (1,1,80), (2,1,81), (7,2,255)]:
            a.putpixel((x,y), (255,255,255,alpha))
        b = Image.new('RGBA', (9, 3))
        b.putpixel((3,1), (255,255,255,255))
        a.save(root/'sprites/images/a.png')
        b.save(root/'sprites/images/b.png')
        a.save(root/'page.png')
        project = ET.Element('assets')
        group = ET.SubElement(project, 'sprites')
        cases = [('separate',0,-1,0), ('union',0,0,0), ('manual',0,-1,2), ('rect',1,-1,2)]
        for name, kind, separate, mode in cases:
            ET.SubElement(group, 'sprite').text = 'sprites/'+name
            s = ET.Element('sprite')
            for key, val in dict(type=0,width=9,height=3,xorig=0,yorigin=0,
                                 colkind=kind,coltolerance=80,sepmasks=separate,
                                 bboxmode=mode,bbox_left=2,bbox_right=7,bbox_top=1,bbox_bottom=2).items():
                ET.SubElement(s,key).text = str(val)
            f = ET.SubElement(s,'frames')
            for i, image in enumerate(('a','b')):
                ET.SubElement(f,'frame',index=str(i)).text = 'images/'+image+'.png'
            ET.ElementTree(s).write(root/f'sprites/{name}.sprite.gmx')
        rooms = ET.SubElement(project,'rooms')
        ET.SubElement(rooms,'room').text = 'rooms/rmTrainstationDownstairs'
        (root/'rooms/rmTrainstationDownstairs.room.gmx').write_text('<room><width>32</width><height>32</height><speed>60</speed><instances/><tiles/></room>')
        ET.ElementTree(project).write(root/'test.project.gmx')
        # No packed visual frames: their omission must not discard source frame
        # indices or collision masks. Null TextureEntry is valid GMS1 data.
        (root/'atlas.json').write_text(json.dumps(dict(Pages=['page.png'],Sprites={},Tiles={})))
        subprocess.run(['dotnet',str(COMPILER),str(root/'test.project.gmx'),str(root/'atlas.json'),str(root/'out.win')],check=True)
        actual = sprites(root/'out.win')
        assert actual['separate'] == (1,2,[bytes.fromhex('808020000100'),bytes.fromhex('000010000000')]), actual['separate']
        assert actual['union'] == (1,2,[bytes.fromhex('808030000100')]), actual['union']
        assert actual['manual'] == (1,2,[bytes.fromhex('000020000100'),bytes.fromhex('000010000000')]), actual['manual']
        assert actual['rect'] == (0,2,[]), actual['rect']
        # Unknown shapes must not silently degrade to rectangle/alpha masks.
        p = root/'sprites/rect.sprite.gmx'
        p.write_text(p.read_text().replace('<colkind>1</colkind>','<colkind>9</colkind>'))
        fail = subprocess.run(['dotnet',str(COMPILER),str(root/'test.project.gmx'),str(root/'atlas.json'),str(root/'bad.win')],capture_output=True,text=True)
        assert fail.returncode != 0 and 'colkind' in fail.stderr, fail
        p.write_text(p.read_text().replace('<colkind>9</colkind>','<colkind>0</colkind>').replace('images/a.png','images/empty.png'))
        (root/'sprites/images/empty.png').write_bytes(b'')
        command = ['dotnet',str(COMPILER),str(root/'test.project.gmx'),str(root/'atlas.json'),str(root/'partial.win')]
        fail = subprocess.run(command,capture_output=True,text=True)
        assert fail.returncode != 0 and 'missing/empty' in fail.stderr, fail
        (root/'allowed.json').write_text('["rect:0"]')
        subprocess.run(command+['--empty-mask-allowlist',str(root/'allowed.json')],check=True)
        manifest = json.loads((root/'partial.win.masks.json').read_text())
        assert len(manifest['UnsupportedFrames']) == 1 and manifest['UnsupportedFrames'][0]['Sprite'] == 'rect', manifest
        assert sprites(root/'partial.win')['rect'][2][0] == bytes(6)
        p.write_text(p.read_text().replace('images/b.png','images/empty.png'))
        fail = subprocess.run(command+['--empty-mask-allowlist',str(root/'allowed.json')],capture_output=True,text=True)
        assert fail.returncode != 0 and 'missing/empty' in fail.stderr, fail
        print('PASS: precise per-frame/union, tolerance boundary, clipping, row packing, frame indices, rectangle, unsupported shape, and explicit single-frame empty-mask allowlist')


if __name__ == '__main__':
    main()
