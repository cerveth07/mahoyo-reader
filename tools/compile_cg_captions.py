"""Compile the reviewed CG placements and texture probes for the native reader."""
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def rect(values):
    if len(values) != 4 or not all(type(v) is int for v in values):
        raise ValueError(f'Invalid CG rectangle: {values}')
    left, top, right, bottom = values
    if not (0 <= left < right <= 8192 and 0 <= top < bottom <= 8192):
        raise ValueError(f'CG rectangle outside available texture bounds: {values}')
    return '{'+','.join(map(str, values))+'}'


def intersects(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def compile_captions():
    path = ROOT/'data-prep/cg-captions.json'
    data = json.loads(path.read_text(encoding='utf8'))
    if data['format'] != 1:
        raise ValueError('Unsupported CG caption manifest format')
    output = ['// Generated from data-prep/cg-captions.json']
    names = set()
    assets = data['assets']
    for index, asset in enumerate(assets):
        name = asset['name']
        if name in names or asset['locale'] not in (-1, 0, 1):
            raise ValueError(f'Duplicate or invalid CG texture: {name}')
        names.add(name)
        jp = asset['japanese']
        rect(jp)
        captions = asset['captions']
        if bool(captions) == bool(asset['locale']):
            raise ValueError(f'Invalid caption/locale combination: {name}')
        if not captions:
            continue
        output.append(f'static constexpr CgCaption cgLines{index}[]={{')
        prior = []
        for entry in captions:
            anchor, slot = entry['anchor'], entry['slot']
            text, px = entry['text'], entry['px']
            if not text or '\0' in text or not 15 <= px <= 56:
                raise ValueError(f'Invalid CG caption in {name}')
            if not all(jp[0] <= a[0] < a[2] <= jp[2] and jp[1] <= a[1] < a[3] <= jp[3] for a in (anchor,slot)):
                raise ValueError(f'CG placement leaves its Japanese region: {name}: {entry}')
            if any(intersects(slot, c['anchor']) for c in captions) or any(intersects(slot,b) for b in prior):
                raise ValueError(f'CG caption intersects another text region: {name}: {entry}')
            prior.append(slot)
            output.append(f'  {{{rect(anchor)},{rect(slot)},{px},L{json.dumps(text,ensure_ascii=False)}}},')
        output.append('};')
    output.append('static constexpr CgAsset cgAssets[]={')
    for index, asset in enumerate(assets):
        captions = asset['captions']
        lines = f'cgLines{index}' if captions else 'nullptr'
        output.append(f'  {{{json.dumps(asset["name"])},{rect(asset["japanese"])},{asset["locale"]},'
                      f'{str(asset["requires_japanese"]).lower()},{str(asset["light"]).lower()},{lines},{len(captions)}}},')
    output.append('};')
    for index, profile in enumerate(data['profiles']):
        width, height = profile['texture']
        if not 32 <= width <= 8192 or not 32 <= height <= 8192 or not 24 <= len(profile['samples']) <= 36:
            raise ValueError(f'Invalid CG texture profile {index}')
        output.append(f'static constexpr CgSample cgSamples{index}[]={{')
        for x, y, value in profile['samples']:
            if not (0 <= x < width and 0 <= y < height and 0 <= value < 2**32):
                raise ValueError(f'Invalid CG probe in profile {index}')
            output.append(f'  {{{x},{y},0x{value:08x}u}},')
        output.append('};')
    output.append('static constexpr CgProfile cgProfiles[]={')
    for index, profile in enumerate(data['profiles']):
        width, height = profile['texture']
        left, top, art_width, art_height = profile['region']
        if not 0 <= profile['asset'] < len(assets):
            raise ValueError(f'Invalid CG asset reference in profile {index}')
        area = rect((left,top,left+art_width,top+art_height))
        output.append(f'  {{{profile["asset"]},{width},{height},{area},'
                      f'cgSamples{index},{len(profile["samples"])}}},')
    output.append('};')
    destination = ROOT/'build/cg_captions.inc'
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text('\n'.join(output)+'\n', encoding='utf8')


if __name__ == '__main__':
    compile_captions()
