"""雨の窓の絵を作る。ぼけた街の明かりの上に、ガラスのしずくを置く"""
import random, math, sys
random.seed(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
n = lambda v: f'{v:.1f}'.rstrip('0').rstrip('.')
COL = {'a': ('#FFC861', '#FF9A3C'), 'b': ('#8FD8FF', '#3F8FE0'), 'p': ('#FFB3D2', '#E0609A'), 'r': ('#FF9080', '#E0402E')}
defs = ['<linearGradient id="sky" x2="0" y2="1"><stop offset="0" stop-color="#0A1230"/><stop offset=".4" stop-color="#221D4C"/><stop offset=".66" stop-color="#4A2B54"/><stop offset=".8" stop-color="#1C1A3E"/><stop offset="1" stop-color="#0A1026"/></linearGradient>']
for k, (hi, lo) in COL.items():
    defs.append(f'<radialGradient id="{k}"><stop offset="0" stop-color="{hi}" stop-opacity=".62"/><stop offset=".8" stop-color="{lo}" stop-opacity=".5"/><stop offset=".93" stop-color="{hi}" stop-opacity=".7"/><stop offset="1" stop-color="{lo}" stop-opacity="0"/></radialGradient>')
# しずく。上が暗く、下に街の明かりがさかさまに映る
for k, (c, m) in {'w': ('#FFE2A8', '#A8703C'), 'c': ('#CDEBFF', '#3F6FA8'), 'm': ('#FFD0E0', '#8A4A80')}.items():
    defs.append(f'<linearGradient id="{k}" x2="0" y2="1"><stop offset="0" stop-color="#070B1C" stop-opacity=".85"/><stop offset=".45" stop-color="{m}" stop-opacity=".55"/><stop offset=".85" stop-color="{c}" stop-opacity=".95"/><stop offset="1" stop-color="{c}" stop-opacity=".5"/></linearGradient>')
defs.append('<g id="d"><path d="M0-11C6-11 9-4 9 2C9 8 5 11 0 11S-9 8-9 2C-9-4-6-11 0-11Z"/><path d="M-5.5-1C-5.5-5-3-7.5-1-8" stroke="#FFF" stroke-width="2" stroke-linecap="round" fill="none" opacity=".85"/></g>')
defs.append('<linearGradient id="t" x2="0" y2="1"><stop offset="0" stop-color="#BFD8FF" stop-opacity="0"/><stop offset="1" stop-color="#CFE2FF" stop-opacity=".3"/></linearGradient>')
RC = ' repeatCount="indefinite"/>'
o = ['<svg viewBox="0 0 800 480">', '<defs>' + ''.join(defs) + '</defs>', '<rect width="800" height="480" fill="url(#sky)"/>',
     '<path d="M0 318V214H66V180H128V236H176V150H226V206H300V250H346V168H408V222H470V128H520V204H590V240H640V186H706V226H760V196H800V318Z" fill="#141738" opacity=".75"/>']
# 街の明かり
def bokeh(m, y0, y1, r0, r1, ks, op):
    s = ''
    for i in range(m):
        x = (i + random.random()) * 800 / m; r = random.uniform(r0, r1)
        s += f'<circle cx="{x:.0f}" cy="{random.uniform(y0, y1):.0f}" r="{r:.0f}" fill="url(#{random.choice(ks)})" opacity="{n(random.uniform(*op))}"/>'
    return s
o.append(f'<g>{bokeh(13, 150, 285, 12, 24, "aaabp", (.4, .7))}</g>')
o.append(f'<g>{bokeh(9, 70, 300, 26, 44, "aabpb", (.3, .5))}<animate attributeName="opacity" values="1;.6;1" dur="9s" repeatCount="indefinite"/></g>')
# 車の明かり（左へ白、右へ赤）
car = lambda y, k, r, a, b, d, t: f'<g><animateTransform attributeName="transform" type="translate" values="{a} {y};{b} {y}" dur="{d}s" begin="-{t}s" repeatCount="indefinite"/><circle r="{r}" fill="url(#{k})"/><circle cx="{n(r*1.5)}" r="{r}" fill="url(#{k})"/></g>'
o += [car(322, 'r', 17, -80, 880, 23, 17), car(336, 'a', 25, 880, -100, 14, 8), car(332, 'a', 21, 880, -100, 20, 3)]
o.append('<g opacity=".4">' + ''.join(f'<ellipse cx="{x}" cy="{y}" rx="{rx}" ry="{ry}" fill="url(#{k})"/>' for x, y, rx, ry, k in ((90, 380, 20, 44, 'a'), (214, 372, 15, 36, 'b'), (330, 384, 22, 46, 'a'), (452, 374, 16, 38, 'p'), (604, 382, 20, 44, 'a'), (724, 374, 15, 36, 'b'))) + '</g>')
o.append(''.join(f'<circle cx="{x}" cy="312" r="{r}" fill="url(#{k})"/>' for x, r, k in ((90, 34, 'a'), (214, 25, 'b'), (330, 38, 'a'), (452, 26, 'p'), (604, 34, 'a'), (724, 25, 'b'))))
# ガラスのしずく
RUN = [(118, 1.7, 'w', 11, 2, 250), (262, 1.35, 'c', 14, 9, 230), (398, 1.9, 'm', 12.500, 6, 270), (640, 1.6, 'w', 13, 11, 240)]
put = []; small = []
def free(x, y, r): return all(math.hypot(x - a, y - b) > r + c + 3 for a, b, c in put) and all(abs(x - q[0]) > 9 * q[1] + r + 1 for q in RUN) and abs(x - 520) > r + 9
for lo, hi, m in ((1.8, 1.8, 4), (1.35, 1.35, 8), (.95, .95, 18), (.55, .55, 30)):
    c = 0
    while c < m:
        s = random.uniform(lo, hi); x, y = random.uniform(24, 776), random.uniform(26, 418)
        if free(x, y, 11 * s): put.append((x, y, 11 * s)); small.append((s, x, y)); c += 1
by = {}
for q, x, y in small: by.setdefault((q, random.choice('wwcm')), []).append(f'<use href="#d" x="{x/q:.0f}" y="{y/q:.0f}"/>')
o.append(''.join(f'<g transform="scale({n(q) if q in (1.8,) else q})" fill="url(#{k})">{"".join(v)}</g>' for (q, k), v in by.items()))
fine = ''
for _ in range(50):
    x, y = random.uniform(14, 786), random.uniform(16, 424)
    if free(x, y, 2): fine += f'M{x:.0f} {y:.0f}h.1'
o.append(f'<path d="{fine}" stroke="#DCE8FF" stroke-width="3" stroke-linecap="round" opacity=".45"/>')
# 太って、流れ落ちる
for x, s, k, d, t, tail in RUN:
    y0 = random.randint(50, 110); ys = [y0, y0, y0 + 60, y0 + 84, y0 + 210, y0 + 236, 560]
    o.append(f'<g><animateTransform attributeName="transform" type="translate" values="{";".join(f"{x} {y}" for y in ys)}" keyTimes="0;.42;.52;.6;.7;.8;1" dur="{n(d)}s" begin="-{t}s" repeatCount="indefinite"/><path d="M0-{tail}Q{n(3*s)}-{tail//2} {n(6*s)} 0H{n(-6*s)}Q{n(-3*s)}-{tail//2} 0-{tail}Z" fill="url(#t)"><animate attributeName="opacity" values="0;0;1;1" keyTimes="0;.42;.5;1" dur="{n(d)}s" begin="-{t}s" repeatCount="indefinite"/></path><g fill="url(#{k})"><animateTransform attributeName="transform" type="scale" values=".1;{s};{n(s*.85)}" keyTimes="0;.42;1" dur="{n(d)}s" begin="-{t}s" repeatCount="indefinite"/><use href="#d"/></g></g>')
# 窓わくと、窓辺のマグカップ
o.append('<path d="M0 0H800V480H0ZM14 14V430H512V14ZM528 14V430H786V14Z" fill="#150F1C" fill-rule="evenodd"/><path d="M14 430V14H512V430M528 430V14H786V430" fill="none" stroke="#6A5070" stroke-width="1.500" opacity=".7"/><path d="M0 428H800V480H0Z" fill="#2B1C26"/><path d="M0 429H800" stroke="#C98F62" stroke-width="2" opacity=".75"/>'.replace('1.500', '1.5'))
o.append('<g fill="none" stroke="#FFF0E0" stroke-width="5" stroke-linecap="round"><g opacity=".2"><path d="M566 366C556 350 576 338 566 320S572 296 566 282M586 362C576 344 596 334 586 314S592 292 586 276"/><animate attributeName="opacity" values=".06;.24;.06" dur="5s" repeatCount="indefinite"/></g></g>')
o.append('<linearGradient id="mug" x2="1"><stop offset="0" stop-color="#E9DCE8"/><stop offset=".5" stop-color="#9A86A8"/><stop offset="1" stop-color="#4A3A58"/></linearGradient>')
o.append('<ellipse cx="578" cy="458" rx="50" ry="7" fill="#120B14" opacity=".7"/><path d="M606 398C634 394 634 434 604 434" fill="none" stroke="#5E4C6C" stroke-width="8"/><path d="M544 382H610V446Q610 458 598 458H556Q544 458 544 446Z" fill="url(#mug)"/><ellipse cx="577" cy="382" rx="33" ry="7" fill="#F4EAF2"/><ellipse cx="577" cy="383" rx="27" ry="4.6" fill="#4A2818"/>')
o.append('</svg>')
# gradient は defs の中へ
g = next(v for v in o if v.startswith('<linearGradient id="mug"')); o.remove(g); o[1] = o[1].replace('</defs>', g + '</defs>')
s = ''.join(o).replace('"0.', '".'); open('pieces/rain-window/p1.svg', 'w', encoding='utf-8', newline='\n').write(s + '\n'); print(len(s))
