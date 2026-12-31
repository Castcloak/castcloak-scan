"""Render synthetic 1080p screens and measure misses and false alarms. Seeds are random words, never a real wallet."""
import random, subprocess, sys, pathlib, textwrap
from concurrent.futures import ThreadPoolExecutor
from PIL import Image, ImageDraw, ImageFont
root = pathlib.Path(__file__).resolve().parent.parent
exe = root / 'build/Release/castcloak-scan.exe'
out = root / 'test/frames'; out.mkdir(exist_ok=True)
words = (root / 'src/bip39-english.txt').read_text().split()
prose = pathlib.Path(sys.argv[1]).read_text(encoding='utf-8', errors='ignore').split()
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 7)
F = lambda px, mono=False: ImageFont.truetype('consola.ttf' if mono else 'segoeui.ttf', px)
K = lambda px: ImageFont.truetype('malgun.ttf', px)
UI = 'Market Limit Stop Order Trade Wallet Spot Margin Futures Funding Price Amount Total Buy Sell Long Short Open Orders History Position Assets Cross Isolated Volume High Low Change Chart Info Depth Trading Data Square Earn Convert Deposit Withdraw Transfer Leverage Liquidation Profit Loss Trigger Cancel All Reduce Only'.split()
KO = '시장가 지정가 매수 매도 주문 수량 가격 총액 거래내역 미체결 입금 출금 지갑 자산 평가손익 수익률 체결 호가 차트 오늘 방송 안녕하세요 비트코인 이더리움 진짜 올라간다 가즈아 형님 후원 감사합니다'.split()
def base(theme): return Image.new('RGB', (1920, 1080), theme[0])
THEMES = [('#ffffff', '#111111'), ('#181a20', '#eaecef'), ('#24272a', '#9a9fa6')]
def exchange(d, fg):
    x = 10
    for w in rng.sample(UI, 22): d.text((x, 8), w, font=F(14), fill=fg); x += d.textlength(w, F(14)) + 18
    for i in range(38):
        d.text((1300, 50 + i*20), f'{rng.uniform(9e4,1e5):,.1f}   {rng.random()*3:.5f}   {rng.random()*300:,.2f}', font=F(13), fill=fg)
        if i % 3 == 0: d.text((1600, 50 + i*20), ' '.join(rng.sample(UI, 3)), font=F(13), fill=fg)
    for i in range(12): d.text((20, 830 + i*20), '  '.join(rng.sample(UI, 6) + rng.sample(KO, 3)), font=K(13), fill=fg)
def chat(d, fg):
    for i in range(40):
        n = rng.randrange(len(prose) - 20)
        d.text((1500, 20 + i*25), f'user{rng.randrange(999)}: ' + (' '.join(rng.sample(KO, 3)) if i % 2 else ' '.join(prose[n:n+6])[:44]), font=K(14), fill=fg)
def article(d, fg):
    n = rng.randrange(len(prose) - 700); y = 40
    for l in textwrap.wrap(' '.join(prose[n:n+600]), 110)[:46]: d.text((60, y), l, font=F(16), fill=fg); y += 22
def txhash(d, fg):
    for i in range(20): d.text((60, 60 + i*30), '0x' + ''.join(rng.choice('0123456789abcdef') for _ in range(64)), font=F(15, True), fill=fg)
def seed(d, fg, bg, px, layout, n=12):
    s = rng.sample(words, n); x, y = 260, 300
    d.rectangle((x-30, y-30, x+px*36, y+px*15), fill=bg)
    if layout == 'line':
        for i in range(0, n, 6): d.text((x, y + i//6*px*1.6), ' '.join(s[i:i+6]), font=F(px), fill=fg)
    elif layout == 'grid':
        for i, w in enumerate(s): d.text((x + i%3*px*11, y + i//3*px*2.5), f'{i+1}. {w}', font=F(px), fill=fg)
    else:
        for i, w in enumerate(s): d.text((x, y + i*px*1.25), f'{i+1} {w}', font=F(px, True), fill=fg)
b58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'
def key(d, fg, kind):
    y = 400
    if kind == 'wif': d.text((260, y), 'K' + ''.join(rng.choice(b58) for _ in range(51)), font=F(16, True), fill=fg)
    if kind == 'hexkey':
        d.text((260, y-40), 'Private Key', font=F(18), fill=fg); d.text((260, y), ''.join(rng.choice('0123456789abcdef') for _ in range(64)), font=F(16, True), fill=fg)
    if kind == 'api':
        d.text((260, y-40), 'API Key / Secret Key', font=F(18), fill=fg); d.text((260, y), ''.join(rng.choice(b58) for _ in range(64)), font=F(16, True), fill=fg)
cases = []
def add(name, bad, draw):
    for t in range(6):
        th = THEMES[t % 3]; im = base(th); draw(ImageDraw.Draw(im), th[1], th[0]); p = out / f'{name}-{t}.bmp'; im.save(p); cases.append((name, bad, p))
for b, f in dict(exchange=exchange, article=article, txhash=txhash).items(): add('ok-'+b, False, lambda d, fg, bg: (f(d, fg), b != 'article' and chat(d, fg)))
add('ok-article2', False, lambda d, fg, bg: article(d, fg)); add('ok-article3', False, lambda d, fg, bg: article(d, fg))
for lay in ('line', 'grid', 'list'):
    for px in (14, 18, 24): add(f'seed-{lay}-{px}', True, lambda d, fg, bg: (exchange(d, fg), chat(d, fg), seed(d, fg, bg, px, lay)))
for k in ('wif', 'hexkey', 'api'): add('key-'+k, True, lambda d, fg, bg: (chat(d, fg), key(d, fg, k)))
def run(chunk): return subprocess.run([exe, '--image', *[str(c[2]) for c in chunk]], capture_output=True, text=True, check=True).stdout.splitlines()
res = {}
with ThreadPoolExecutor(1) as ex:
    for ls in ex.map(run, [cases]):
        for l in ls: n, r, s, ms, w, run = l.split('\t'); res[n] = (r, float(s), float(ms), int(w), run)
tot = {True: [0, 0], False: [0, 0]}
for name in dict.fromkeys(c[0] for c in cases):
    g = [c for c in cases if c[0] == name]; rs = [res[c[2].name] for c in g]; bad = g[0][1]
    right = sum((r[0] != 'clean') == bad for r in rs); tot[bad][0] += right; tot[bad][1] += len(rs)
    print(f'{name:16} right {right}/{len(rs)}  scores {" ".join(f"{r[1]:.1f}" for r in rs):32} max {max(r[2] for r in rs):.0f} ms  words {max(r[3] for r in rs)}')
for c in cases:
    r = res[c[2].name]
    if (r[0] != 'clean') != c[1]: print('WRONG', c[2].name, r[0], r[1], r[4])
print(f'secrets caught {tot[True][0]}/{tot[True][1]}   safe screens passed {tot[False][0]}/{tot[False][1]}')
