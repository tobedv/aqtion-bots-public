#!/usr/bin/env python3
"""looks.py PACKS OUT : small pictures of the scopes, crosshairs, number and icon sets, for the player's profile.

Reads the packs aq2pro and common, writes OUT/looks/*.webp and OUT/looks.json. Needs Pillow."""
import hashlib, io, json, pathlib, sys, zipfile
from PIL import Image, ImageChops

packs, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
listed = json.loads((pathlib.Path(__file__).parent / 'packs.json').read_text())['packs']
Z = [zipfile.ZipFile(packs / listed[n]['file']) for n in ('aq2pro', 'common')]
(out / 'looks').mkdir(parents=True, exist_ok=True)
for old in (out / 'looks').glob('*.webp'):
    old.unlink()


def read(*names):
    for n in names:
        for z in Z:
            if n in z.namelist():
                im = Image.open(io.BytesIO(z.read(n)))
                full = im.convert('RGBA')
                if im.mode == 'P' and n.endswith('.pcx'):  # colour 255 of the game's palette is nothing
                    full.putalpha(im.point(lambda i: 0 if i == 255 else 255, 'L'))
                return full
    raise SystemExit('no ' + ' or '.join(names))


def write(name, im):
    b = io.BytesIO()
    im.save(b, 'WEBP', lossless=True, method=6)
    path = 'looks/%s-%s.webp' % (name, hashlib.sha256(b.getvalue()).hexdigest()[:12])
    (out / path).write_bytes(b.getvalue())
    return path


def fit(im, w, h):
    s = min(w / im.width, h / im.height)
    im = im.resize((max(1, round(im.width * s)), max(1, round(im.height * s))), Image.LANCZOS)
    to = Image.new('RGBA', (w, h))
    to.paste(im, ((w - im.width) // 2, (h - im.height) // 2))
    return to


def row(ims, w, h, cell):
    to = Image.new('RGBA', (w, h))
    x = (w - cell * len(ims)) // 2
    for im in ims:
        to.paste(fit(im, cell, h), (x, 0))
        x += cell
    return to


def scope(n):
    im = read(f'aq2pro/scope{n}/scope2x.png') if n else read('pics/scope2x.png', 'pics/scope2x.pcx')
    # the whole circle, half as large; of four points the most solid one, so that thin lines stay
    side = im.height
    x = (im.width - side) // 2
    im = im.crop((x, 0, x + side, side))
    if side > 320:
        half = [im.crop((dx, dy, side + dx, side + dy)).resize((side // 2, side // 2), Image.NEAREST) for dx in (0, 1) for dy in (0, 1)]
        im = half[0]
        for other in half[1:]:
            more = ImageChops.subtract(other.getchannel('A'), im.getchannel('A')).point(lambda v: 255 if v else 0)
            im.paste(other, (0, 0), more)
    return im


def crosshair(n):
    im = read(f'pics/ch{n}.png', f'pics/ch{n}.pcx')
    # the game colours it, so only light and dark count here
    white = im.convert('L').convert('RGBA')
    white.putalpha(im.getchannel('A'))
    box = white.getchannel('A').getbbox()
    side = max(max(abs(v - im.width / 2) for v in box), 8)
    c = (im.width / 2, im.height / 2)
    return white.crop([round(v) for v in (c[0] - side, c[1] - side, c[0] + side, c[1] + side)]).resize((64, 64), Image.LANCZOS)


def numbers(n):
    digit = lambda d: read(*([f'aq2pro/hudn/{n}/num_{d}.png'] if n else []), f'pics/num_{d}.png', f'pics/num_{d}.pcx')
    return row([digit(d) for d in '10057'], 256, 96, 48)


ICONS = ['i_health', 'w_mk23', 'w_mp5', 'w_m4', 'w_super90', 'w_sniper', 'w_knife', 'p_silencer']


def icons(n):
    own = f'aq2pro/hudi/{n}' if n else 'pics'
    return row([read(f'{own}/{i}.png', f'{own}/{i}.pcx', f'pics/{i}.png', f'pics/{i}.pcx') for i in ICONS], 320, 40, 40)


sets = {
    # '' is the game's own: the config has no line for it
    'scope': ('#scope', '', 20, 'Scope', scope),
    'crosshair': ('crosshair', '1', 20, 'Crosshair', crosshair),
    'numbers': ('#hudn', '', 10, 'Numbers', numbers),
    'icons': ('#hudi', '', 8, 'Icons', icons),
}
looks = {
    key: {'cvar': cvar, 'usual': usual, 'options': ([] if usual else [
        {'value': '', 'name': 'Standard', 'image': write(f'{key}0', draw(0))}]) + [
        {'value': str(i), 'name': f'{name} {i}', 'image': write(f'{key}{i}', draw(i))} for i in range(1, n + 1)]}
    for key, (cvar, usual, n, name, draw) in sets.items()
}
(out / 'looks.json').write_text(json.dumps(looks, indent=1) + '\n')
print(sum(p.stat().st_size for p in (out / 'looks').iterdir()) // 1000, 'kB in', len(list((out / 'looks').iterdir())))
