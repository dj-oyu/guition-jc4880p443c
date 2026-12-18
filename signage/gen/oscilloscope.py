"""古いオシロスコープ。1 ページ目:管面のゆがみ、掃引する光の点、残光。倍音を 1 つずつ足して方形波に近づける。
2 ページ目: 回る円を継ぎ足すと、その先の高さが足し算した波になる"""
import math, re
CX, CY, W, H = 292, 218, 244, 178          # 管面の中心と、半分の幅・高さ
CYC, SW = 28, 3.5                           # ひと回りと、掃引 1 回の秒
RC = ' repeatCount="indefinite"/>'
f = lambda v: f'{v:.1f}'.rstrip('0').rstrip('.').replace('-0.', '-.') or '0'
def warp(u, v):                             # u, v は -1〜1。外ほど内へ縮めると、線が外へふくらむ
    k = 1.03 - .105 * (u * u + v * v); return CX + W * u * k, CY + H * v * k
def smooth(pts, close=False):               # 点を通るなめらかな線。相対座標で短く書く
    n = len(pts); g = (lambda i: pts[i % (n - 1)]) if close else (lambda i: pts[max(0, min(n - 1, i))])
    x, y = round(pts[0][0]), round(pts[0][1]); d = f'M{x} {y}c'; out = []
    for i in range(n - 1):
        a, b, c, e = g(i - 1), pts[i], pts[i + 1], g(i + 2)
        q = (b[0] + (c[0] - a[0]) / 6, b[1] + (c[1] - a[1]) / 6, c[0] - (e[0] - b[0]) / 6, c[1] - (e[1] - b[1]) / 6, *c); r = [round(v) for v in q]
        out += [str(r[j] - (x, y)[j % 2]) for j in range(6)]; x, y = r[4], r[5]
    return (d + ' '.join(out)).replace(' -', '-')
def line(p, q):
    a, m, b = warp(*p), warp((p[0] + q[0]) / 2, (p[1] + q[1]) / 2), warp(*q); g = lambda v: f'{v:.0f}'
    return f'M{g(a[0])} {g(a[1])}Q{g(2*m[0]-(a[0]+b[0])/2)} {g(2*m[1]-(a[1]+b[1])/2)} {g(b[0])} {g(b[1])}'
grid = ''.join(line((i / 5, -1), (i / 5, 1)) for i in range(-4, 5)) + ''.join(line((-1, i / 4), (1, i / 4)) for i in range(-3, 4))
axis = line((0, -1), (0, 1)) + line((-1, 0), (1, 0))
def wave(h, n):
    t = lambda u: 2 * math.pi * 2 * (u + 1) / 2
    return smooth([warp(u, -.62 * sum(math.sin(k * t(u)) / k for k in h)) for u in (-1.04 + 2.08 * i / n for i in range(n + 1))])
WAVES = [([1], 18, '1f'), ([1, 3], 32, '1f + 3f'), ([1, 3, 5], 42, '1f + 3f + 5f'), ([1, 3, 5, 7, 9], 62, '1f + 3f + 5f + 7f + 9f')]
N = 50; L = [warp(.74 * math.sin(3 * t), .06 - .7 * math.sin(4 * t)) for t in (2 * math.pi * i / N for i in range(N + 1))]
glass = f'M{CX-W+12} {CY-H+16}Q{CX} {CY-H-18} {CX+W-12} {CY-H+16}Q{CX+W+18} {CY} {CX+W-12} {CY+H-16}Q{CX} {CY+H+18} {CX-W+12} {CY+H-16}Q{CX-W-18} {CY} {CX-W+12} {CY-H+16}Z'
X0, WW = CX - W - 8, 2 * W + 16
k = lambda t: f(t / CYC * 1000).lstrip('0') and f'{t/CYC:.3f}'.rstrip('0').rstrip('.').replace('0.', '.') or '0'
defs = f'<clipPath id="s"><path d="{glass}"/></clipPath>'
defs += '<radialGradient id="t"><stop offset="0" stop-color="#2F9A78" stop-opacity=".3"/><stop offset=".62" stop-color="#1C6A58" stop-opacity=".16"/><stop offset="1" stop-color="#000" stop-opacity=".5"/></radialGradient>'
defs += '<linearGradient id="c"><stop offset="0" stop-color="#051813" stop-opacity=".82"/><stop offset=".5" stop-color="#051813" stop-opacity="0"/><stop offset=".502" stop-color="#051813" stop-opacity=".82"/><stop offset="1" stop-color="#051813" stop-opacity="0"/></linearGradient>'
for i, (h, n, _) in enumerate(WAVES):
    a, b = i * SW, (i + 2) * SW
    v = [-WW, -WW, WW, WW] if i else [-WW, WW, WW]; kt = ['0', k(a), k(b), '1'] if i else ['0', k(b), '1']
    defs += f'<path id="w{i}" d="{wave(h, n)}"/><clipPath id="k{i}"><rect x="{X0}" y="20" width="{WW}" height="400"><animateTransform attributeName="transform" type="translate" values="{";".join(f"{q} 0" for q in v)}" keyTimes="{";".join(kt)}" dur="{CYC}s"{RC}</rect></clipPath>'
defs += f'<clipPath id="h"><rect x="{X0-9}" y="20" width="9" height="400"><animateTransform attributeName="transform" type="translate" values="0 0;{WW} 0" dur="{SW}s"{RC}</rect></clipPath>'
defs += f'<path id="l" d="{smooth(L, True)}"/>'
glow = lambda i, o='': f'<use href="#{i}" stroke="#4DFF9A" stroke-width="10" opacity=".26"/><use href="#{i}" stroke="#C4FFD8" stroke-width="2.6"/>' + o
def show(t0, t1, body, a='0;0;1;1;0;0', e=.004):
    kt = [0, t0 / CYC, t0 / CYC + e, t1 / CYC - e, t1 / CYC, 1]; v = a.split(';')
    if t0 == 0: kt, v = kt[2:], v[2:]; kt[0] = 0
    if t1 == CYC: kt, v = kt[:-1], v[:-1]
    return f'<g opacity="0"><animate attributeName="opacity" values="{";".join(v)}" keyTimes="{";".join(f"{q:.3f}".rstrip("0").rstrip(".") for q in kt)}" dur="{CYC}s"{RC}{body}</g>'
label = lambda t: f'<text x="86" y="82" font-size="20" fill="#8CF0B4" stroke="none">{t}</text>'
scr = f'<rect width="640" height="440" fill="#051813"/><g fill="none" stroke-linecap="round" stroke-linejoin="round">'
scr += ''.join(f'<g clip-path="url(#k{i})">{glow(f"w{i}")}</g>' for i in range(4))
scr += show(0, 5 * SW, f'<rect x="{X0-WW}" y="20" width="{2*WW}" height="400" fill="url(#c)" stroke="none"><animateTransform attributeName="transform" type="translate" values="0 0;{WW} 0" dur="{SW}s"{RC}</rect>')
scr += ''.join(show(i * SW, (i + 1) * SW, f'<g clip-path="url(#h)"><use href="#w{i}" stroke="#FFF" stroke-width="6"/></g>' + label(w[2])) for i, w in enumerate(WAVES))
scr += show(5 * SW, CYC, glow('l', f'<g fill="#FFF"><animateMotion dur="5s" repeatCount="indefinite"><mpath href="#l"/></animateMotion><circle r="13" fill="#7CFFB4" opacity=".4"/><circle r="5"/></g>') + label('X-Y  3 : 4'), e=.02)
scr += '</g>'
scr += f'<path d="{grid}" stroke="#7FD8AC" opacity=".3" fill="none"/><path d="{axis}" stroke="#9CF0C4" stroke-width="1.4" opacity=".5" fill="none"/>'
scr += f'<ellipse cx="{CX}" cy="{CY}" rx="300" ry="220" fill="url(#t)"><animate attributeName="opacity" values="1;.86;1;.94;1" dur="1.7s"{RC}</ellipse>'
scr += '<path d="M66 190Q62 100 84 62 200 44 330 46 150 66 112 96 78 124 66 190Z" fill="#E8FFF4" opacity=".1"/>'
defs += '<linearGradient id="b" x2=".3" y2="1"><stop offset="0" stop-color="#93A08A"/><stop offset=".5" stop-color="#6F7D6A"/><stop offset="1" stop-color="#48533F"/></linearGradient><linearGradient id="m" x2="1" y2="1"><stop offset="0" stop-color="#F4F1E2"/><stop offset=".5" stop-color="#77786C"/><stop offset="1" stop-color="#D4D2C2"/></linearGradient><radialGradient id="n" cx=".36" cy=".3" r=".8"><stop offset="0" stop-color="#6A625C"/><stop offset=".5" stop-color="#2A2523"/><stop offset="1" stop-color="#0E0B0A"/></radialGradient><radialGradient id="a"><stop offset="0" stop-color="#FFF0B8"/><stop offset=".5" stop-color="#FF9A2E"/><stop offset="1" stop-color="#A63A0C"/></radialGradient>'
CREAM = '#F3EBD0'
def knob(x, y, q, ang, anim=''):
    n = 2 * math.pi * (q + 9) * .75 / 10
    return f'<circle cx="{x}" cy="{y}" r="{q+9}" fill="none" stroke="{CREAM}" stroke-width="6" stroke-dasharray="1.6 {n-1.6:.2f}" transform="rotate(135 {x} {y})" opacity=".8"/><circle cx="{x+3}" cy="{y+5}" r="{q+1}" opacity=".35"/><circle cx="{x}" cy="{y}" r="{q}" fill="url(#n)"/><circle cx="{x}" cy="{y}" r="{f(q*.62)}" fill="url(#n)" stroke="#57504A"/><path d="M{x} {f(y-q*.5)}V{y-q+2}" stroke="{CREAM}" stroke-width="4" stroke-linecap="round" transform="rotate({ang} {x} {y})">{anim}</path>'
tx = lambda x, y, t, z=14, c=CREAM: f'<text x="{x}" y="{y}" font-size="{z}" fill="{c}" text-anchor="middle">{t}</text>'
# 波を足すたびに、つまみが 1 目盛り回る
ks = [0]; vs = [-120]
for i in range(1, 6): ks += [i * SW - .25, i * SW]; vs += [vs[-1], vs[-1] + 40]
ks.append(CYC); vs.append(vs[-1])
turn = f'<animateTransform attributeName="transform" type="rotate" values="{";".join(f"{v} 674 104" for v in vs)}" keyTimes="{";".join(f"{q/CYC:.3f}".rstrip("0").rstrip(".") if q else "0" for q in ks)}" dur="{CYC}s"{RC}'
def body(scr, knob1):
 o = f'<rect width="800" height="480" fill="#17110D"/><rect x="6" y="6" width="788" height="462" rx="20" fill="url(#b)"/><path d="M22 9H778" stroke="#D6DECB" stroke-width="3" opacity=".6"/>'
 o += f'<rect x="24" y="18" width="536" height="402" rx="54" fill="url(#m)"/><rect x="31" y="25" width="522" height="388" rx="48" fill="#100E0D"/><path d="{glass}" stroke="#000" stroke-width="16" fill="none"/><g clip-path="url(#s)">{scr}</g>'
 o += '<rect x="574" y="26" width="200" height="386" rx="10" fill="#39443A" opacity=".55"/>'
 o += knob1 + tx(674, 172, 'HARMONICS', 15) + '<g id="q">' + knob(622, 228, 22, -40) + '</g><use href="#q" x="104"/>' + tx(622, 278, 'INTENSITY') + tx(726, 278, 'FOCUS')
 o += '<g id="j"><circle cx="622" cy="332" r="17" fill="url(#m)"/><circle cx="622" cy="332" r="11" fill="#14100E"/><circle cx="622" cy="332" r="4" fill="#E8C874"/></g><use href="#j" x="104"/>' + tx(622, 372, 'CH 1') + tx(726, 372, 'CH 2')
 o += f'<circle cx="674" cy="392" r="9" fill="url(#a)" stroke="#2A2018" stroke-width="3"/>'
 o += f'<rect x="196" y="430" width="192" height="28" rx="4" fill="#2A211B" stroke="#C9B98A" stroke-width="1.5"/>' + tx(292, 450, 'OSCILLOSCOPE', 17, '#E9D9A6')
 o += '<g id="v"><circle cx="22" cy="450" r="6" fill="url(#m)"/><path d="M18 452L26 448" stroke="#3A382E" stroke-width="2"/></g><use href="#v" x="756"/>'
 return o
def save(n, defs, o):
    s = f'<svg viewBox="0 0 800 480"><defs>{defs}</defs>{o}</svg>\n'; open(f'pieces/oscilloscope/{n}.svg', 'w', encoding='utf-8', newline='\n').write(s); print(n, len(s))
common = defs[defs.index('<linearGradient id="b"'):]; lit = defs[defs.index('<radialGradient id="t"'):defs.index('<linearGradient id="c"')]
save('p1', defs, body(scr, knob(674, 104, 36, -120, turn)))

# ---- 2 ページ目。腕の長さと波の形を同じ割合で変えるので、光の点はいつも波の先に乗る
T, P, A = 4, 120, 80                         # 1 回転の秒、波 1 つの幅、1f の高さ
OX, X1 = 180, 306                            # 円の中心と、波が始まる所
R = [A, A / 3, A / 5]; N2 = 24
STEP = [0, 8, 10, 18, 20, 32]                # 3f を 8〜10 秒、5f を 18〜20 秒に足す
C2 = STEP[-1]; kt2 = ';'.join(f'{q/C2:.4f}'.rstrip('0').rstrip('.') or '0' for q in STEP); an = f'keyTimes="{kt2}" dur="{C2}s"{RC}'
def wave2(h):                                # x = 0 が今の高さ。右へ行くほど昔
    y = lambda i: -sum(A / k * math.sin(k * 2 * math.pi * (-i / N2)) for k in h)
    p = [(i * P / N2, y(i)) for i in range(-1, N2 + 2)]; g = lambda v: re.sub(r'^(-?)0\.', r'\1.', f'{v:.1f}'.removesuffix('.0').replace('-0.0', '0'))
    q = []; px, py = 0, round(p[1][1], 1); d = f'M0 {g(py)}s'          # 等間隔に通る点なので、前の接線の折り返し（s）で書ける
    d = f'M0 {g(py)}c{g((p[2][0] - p[0][0]) / 6)} {g((p[2][1] - p[0][1]) / 6)} '
    for i in range(1, N2 + 1):
        a, c, e = p[i], p[i + 1], p[i + 2]
        q += [c[0] - (e[0] - a[0]) / 6 - px, c[1] - (e[1] - a[1]) / 6 - py, c[0] - px, c[1] - py]
        if i == 1: q.append('s')
        px, py = round(px + round(q[-3 if i == 1 else -2], 1), 1), round(py + round(q[-2 if i == 1 else -1], 1), 1)
    return (d + ' '.join(v if v == 's' else g(v) for v in q)).replace(' s ', 's').replace(' -', '-')
W1, W2, W3 = wave2([1]), wave2([1, 3]), wave2([1, 3, 5])
grow = lambda i, r: ';'.join(f(r if j >= 2 * i else 0) for j in range(6))
spin = lambda v: f'<animateTransform attributeName="transform" type="rotate" values="0;{v}" dur="{T}s"{RC}'
def arm(i, inner):                           # 長さ r の腕が回り、その先に次の円が付く
    r = R[i]; size = f'<animate attributeName="r" values="{grow(i, r)}" {an}' if i else ''
    reach = f'<animateTransform attributeName="transform" type="translate" values="{";".join(v + " 0" for v in grow(i, r).split(";"))}" {an}' if i else ''
    rod = f'<animate attributeName="x2" values="{grow(i, r)}" {an}' if i else ''
    c = ['#4DFF9A', '#FFD27A', '#FF9E8A'][i]; r0 = 0 if i else r
    return (f'<circle r="{f(r0)}" stroke="{c}" stroke-width="1.6" opacity=".7">{size}</circle><g>{spin(-360 if i == 0 else -720)}'
            f'<line x2="{f(r0)}" stroke="{c}" stroke-width="3.4">{rod}</line><g transform="translate({f(r0)} 0)">{reach}{inner}</g></g>')
d2 = lit + common + f'<clipPath id="s"><path d="{glass}"/></clipPath><clipPath id="r"><rect x="{X1}" y="20" width="300" height="400"/></clipPath>'
d2 += f'<path id="w" d="{W1}"><animate attributeName="d" values="{W1};{W1};{W2};{W2};{W3};{W3}" {an}</path>'
d2 += f'<g id="y">{"".join(f"""<use href="#w" x="{x * P}"/>""" for x in range(-1, 2))}</g>'
run = f'<animateTransform attributeName="transform" type="translate" values="{X1} {CY};{X1 + P} {CY}" dur="{T}s"{RC}'
lab = lambda i, t, x, c: f'<text x="{x}" y="82" font-size="20" fill="{c}" stroke="none" opacity="{0 if i else 1}">{t}' + (f'<animate attributeName="opacity" values="{grow(i, 1)}" {an}' if i else '') + '</text>'
net = f'<path d="{grid}" stroke="#7FD8AC" opacity=".22" fill="none"/><path d="{axis}" stroke="#9CF0C4" stroke-width="1.4" opacity=".4" fill="none"/>'
# 先端から右へ、水平な線を波まで引く。腕の回転を打ち消して傾かないようにし、波の側は地の色で隠す
tip = f'<g>{spin(1800)}<path d="M0 0H300" stroke="#FFF" stroke-width="1.6" stroke-dasharray="6 5" opacity=".8"/></g><circle r="11" fill="#7CFFB4" opacity=".4" stroke="none"/><circle r="5" fill="#FFF" stroke="none"/>'
s2 = f'<rect width="640" height="440" fill="#051813"/><g fill="none" stroke-linecap="round"><g transform="translate({OX} {CY})">{arm(0, arm(1, arm(2, tip)))}</g><rect x="{X1}" y="20" width="300" height="400" fill="#051813"/>{net}'
s2 += f'<g clip-path="url(#r)"><g>{run}<use href="#y" stroke="#4DFF9A" stroke-width="10" opacity=".26"/><use href="#y" stroke="#C4FFD8" stroke-width="2.6"/></g></g>'
s2 += lab(0, '1f', 92, '#4DFF9A') + lab(1, '+ 3f', 120, '#FFD27A') + lab(2, '+ 5f', 164, '#FF9E8A') + '</g>'
s2 += f'<ellipse cx="{CX}" cy="{CY}" rx="300" ry="220" fill="url(#t)"><animate attributeName="opacity" values="1;.86;1;.94;1" dur="1.7s"{RC}</ellipse><path d="M66 190Q62 100 84 62 200 44 330 46 150 66 112 96 78 124 66 190Z" fill="#E8FFF4" opacity=".1"/>'
turn2 = f'<animateTransform attributeName="transform" type="rotate" values="{";".join(f"{v} 674 104" for v in (-120, -120, -80, -80, -40, -40))}" {an}'
save('p2', d2, body(s2, knob(674, 104, 36, -120, turn2)))
