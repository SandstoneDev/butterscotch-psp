"""Compare emitted GMS1 masks with original GMX/PNG alpha using Pillow.

python verify_gmx_masks.py OUTPUT_WIN SOURCE_PROJECT
Reports all byte differences; does not execute game binaries or modify sources.
"""
from pathlib import Path
import argparse
import json
import xml.etree.ElementTree as ET
from PIL import Image, ImageChops
from test_gmx_masks import sprites


def verify(win, project):
    emitted = sprites(win)
    manifest_path = Path(str(win)+'.masks.json')
    unsupported = {(f['Sprite'], f['Frame']) for f in json.loads(manifest_path.read_text())['UnsupportedFrames']} if manifest_path.exists() else set()
    checked = mask_count = payload = pixels = missing_pixels = 0
    differences = []
    for node in ET.parse(project).getroot().iter('sprite'):
        if node.text is None or node.text.strip() == '' or len(node):
            continue
        relative = node.text.strip().replace('\\','/')
        if '/' not in relative:
            continue
        name = Path(relative).name
        path = project.parent / (relative+'.sprite.gmx')
        source = ET.parse(path).getroot()
        frames = source.findall('frames/frame')
        shape, frame_count, actual = emitted[name]
        assert frame_count == len(frames), (name,frame_count,len(frames))
        kind = int(source.findtext('colkind'))
        if kind == 1:
            assert shape == 0 and actual == [], name
            checked += 1
            continue
        assert kind == 0 and shape == 1, (name,kind,shape)
        expected = []
        tolerance = int(source.findtext('coltolerance'))
        for i, frame in enumerate(frames):
            image_path = path.parent/frame.text.replace('\\','/')
            if (name,i) in unsupported:
                assert image_path.stat().st_size == 0, image_path
                expected.append(Image.new('L',(int(source.findtext('width')),int(source.findtext('height')))))
                missing_pixels += int(source.findtext('width'))*int(source.findtext('height'))
                continue
            with Image.open(image_path) as image:
                mask = image.convert('RGBA').getchannel('A').point(lambda a: 255 if a > tolerance else 0)
            if int(source.findtext('bboxmode')) == 2:
                limits = tuple(int(source.findtext('bbox_'+k)) for k in ['left','top','right','bottom'])
                clipped = Image.new('L', mask.size)
                box = (limits[0],limits[1],limits[2]+1,limits[3]+1)
                clipped.paste(mask.crop(box),box)
                mask = clipped
            if int(source.findtext('sepmasks')) != 0 or not expected:
                expected.append(mask)
            else:
                expected[0] = ImageChops.lighter(expected[0],mask)
        wanted = [m.convert('1',dither=Image.Dither.NONE).tobytes() for m in expected]
        if actual != wanted:
            differences.append(name)
        checked += 1
        mask_count += len(wanted)
        payload += sum(map(len,wanted))
        pixels += sum(m.width*m.height for m in expected)
    report = dict(sprites=checked,masks=mask_count,packed_bytes=payload,pixels_compared=pixels-missing_pixels,
                  unsupported_frames=sorted(unsupported),different_sprites=differences)
    print(json.dumps(report,indent=2))
    assert not differences, differences


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('win',type=Path)
    parser.add_argument('project',type=Path)
    args = parser.parse_args()
    verify(args.win.resolve(),args.project.resolve())
