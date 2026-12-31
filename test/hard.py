"""Hard-to-read seed phrases: tiny text, paper held to a camera, handwriting-style fonts. Synthetic words only."""
import random, subprocess, pathlib, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter
root = pathlib.Path(__file__).resolve().parent.parent; out = root/'test/frames'; out.mkdir(exist_ok=True)
words = (root/'src/bip39-english.txt').read_text().split(); rng = random.Random(int(sys.argv[1]) if len(sys.argv) > 1 else 5)
N = 6; cases = []
def F(n, s): return ImageFont.truetype(n, s)
def tiny(px, dark):
    im = Image.new('RGB', (1920, 1080), '#181a20' if dark else 'white'); d = ImageDraw.Draw(im); s = rng.sample(words, 12)
    for i, w in enumerate(s): d.text((400 + i%3*px*10, 400 + i//3*px*2.4), f'{i+1}. {w}', font=F('segoeui.ttf', px), fill='#eaecef' if dark else '#111')
    return im
def paper(font, size, angle, blur):
    s = rng.sample(words, 12); p = Image.new('RGBA', (760, 620), (236, 230, 216, 255)); d = ImageDraw.Draw(p)
    for i, w in enumerate(s): d.text((60 + i%2*340 + rng.randint(-6, 6), 50 + i//2*92 + rng.randint(-6, 6)), f'{i+1}. {w}', font=F(font, size), fill=(38, 44, 84, 255))
    p = p.rotate(angle, expand=True, resample=Image.BICUBIC); w, h = p.size
    p = p.transform((w, h), Image.PERSPECTIVE, (1, .05, -10, .03, 1, -8, .00006, .00005), Image.BICUBIC)
    room = np.linspace(60, 120, 1920)[None, :, None] * np.array([1, .9, .8]) * np.ones((1080, 1, 1)); im = Image.fromarray(room.astype('uint8')).convert('RGBA')
    im.alpha_composite(p, (500, 180)); im = im.convert('RGB').filter(ImageFilter.GaussianBlur(blur)); a = np.asarray(im).astype(float)
    a = a * np.linspace(.75, 1.1, 1080)[:, None, None] + np.random.default_rng(rng.randrange(9**9)).normal(0, 6, a.shape)
    return Image.fromarray(a.clip(0, 255).astype('uint8'))
def add(name, f):
    for t in range(N): p = out/f'hard-{name}-{t}.bmp'; f(t).save(p); cases.append((name, p))
for px in (8, 9, 10, 11, 12): add(f'tiny-{px}', lambda t: tiny(px, t % 2))
A = [0, 3, -4, 7, -8, 12]
for name, font, size in (('paper-print', 'arial.ttf', 40), ('paper-small', 'arial.ttf', 24), ('hand-segoeprint', 'segoepr.ttf', 40), ('hand-inkfree', 'Inkfree.ttf', 46), ('hand-segoescript', 'segoesc.ttf', 40)):
    add(name, lambda t: paper(font, size, A[t], 1.0))
r = {}
for l in subprocess.run([root/'build/Release/castcloak-scan.exe', '--image', *[str(p) for _, p in cases]], capture_output=True, text=True, check=True).stdout.splitlines():
    n, rule, score, ms, *_ = l.split('\t'); r[n] = (rule, float(score), float(ms))
for name in dict.fromkeys(c[0] for c in cases):
    g = [r[p.name] for n, p in cases if n == name]; print(f'{name:17} caught {sum(x[0] != "clean" for x in g)}/{len(g)}  scores {" ".join(f"{x[1]:.1f}" for x in g)}  max {max(x[2] for x in g):.0f} ms')
