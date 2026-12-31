"""Secrets that appear bit by bit in a screen that keeps moving, so the scanner reads only parts of it. usage: partial.py [scanner.exe]"""
import random, subprocess, sys, pathlib
from PIL import Image, ImageDraw, ImageFont
root = pathlib.Path(__file__).resolve().parent.parent
exe = sys.argv[1] if len(sys.argv) > 1 else root / 'build/Release/castcloak-scan.exe'
out = root / 'test/frames'; out.mkdir(exist_ok=True)
words = (root / 'src/bip39-english.txt').read_text().split(); rng = random.Random(3)
F = lambda px, name='segoeui.ttf': ImageFont.truetype(name, px)
rows = {}
def screen(secret, step):
    im = Image.new('RGB', (1920, 1080), '#181a20'); d = ImageDraw.Draw(im)
    for i in range(48):  # an order book where a few rows change each time, on both sides
        for x in (30, 1450):
            if (x, i) not in rows or rng.random() < .1: rows[x, i] = f'{rng.uniform(9e4, 1e5):,.1f}   {rng.random():.5f}   {rng.random()*300:,.2f}'
            d.text((x, 20 + i*22), rows[x, i], font=F(14), fill='#eaecef')
    for _ in range(60):  # a moving picture without text
        x, y = rng.randrange(500, 1300), rng.randrange(800, 1040); d.rectangle((x, y, x + rng.randrange(8, 90), y + rng.randrange(8, 40)), fill=tuple(rng.randrange(256) for _ in range(3)))
    secret(d, step); return im
def phrase(px, columns, n=12):
    s = rng.sample(words, n); x0, y0 = rng.randrange(420, 700), rng.randrange(60, 400)
    return n, lambda d, k: [d.text((x0 + i % columns*px*11, y0 + i//columns*px*2), (f'{i+1}. ' if columns < 6 else '') + w, font=F(px), fill='white') for i, w in enumerate(s[:k])]
def key(px, kind):
    s = 'K' + ''.join(rng.choice('123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz') for _ in range(51)) if kind == 'wif' else ''.join(rng.choice('0123456789abcdef') for _ in range(64))
    y = rng.randrange(60, 600)
    return 4, lambda d, k: [d.text((480, y), 'Private Key', font=F(18), fill='white'), d.text((480, y + 40), s[:len(s)*k//4], font=F(px, 'consola.ttf'), fill='white')]
nothing = lambda d, k: None
cases = [phrase(px, c) for px in (14, 18, 24) for c in (1, 2, 3)] + [phrase(16, 4, 24)] + [key(px, k) for px in (16, 20) for k in ('wif', 'hex')]
missed = false = 0; times = []
for number, (steps, draw) in enumerate(cases):
    for mode, plan in dict(typed=[0]*3 + list(range(1, steps + 1)) + [steps]*2, sudden=[0]*4 + [steps]*2).items():
        paths = []
        for i, k in enumerate(plan):
            p = out / f'part-{i:02}.bmp'; screen(draw if k else nothing, k).save(p); paths.append(str(p))
        got = [l.split('\t') for l in subprocess.run([exe, '--image', *paths], capture_output=True, text=True, check=True).stdout.splitlines()]
        times += [float(g[3]) for g, k in zip(got[1:], plan[1:])]
        early = [k for g, k in zip(got, plan) if g[1] != 'clean' and k == 0]; full = [g[1] for g, k in zip(got, plan) if k == steps]
        missed += 'clean' in full; false += bool(early)
        if 'clean' in full or early: print('WRONG', number, mode, [(k, g[1]) for g, k in zip(got, plan)])
print(f'missed {missed}/{2*len(cases)}  false alarms {false}/{2*len(cases)}  scan average {sum(times)/len(times):.0f} ms, longest {max(times):.0f} ms')
