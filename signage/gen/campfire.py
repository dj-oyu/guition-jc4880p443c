"""焚き火の絵を作る"""
import random, math, sys
random.seed(int(sys.argv[1]) if len(sys.argv) > 1 else 3)
RC = ' repeatCount="indefinite"/>'
FX, FY = 440, 424
op = lambda a: '' if a == 1 else f' stop-opacity="{a}"'
def rg(i, stops, extra=''): return f'<radialGradient id="{i}"{extra}>' + ''.join(f'<stop offset="{o}" stop-color="{c}"{op(a)}/>' for o, c, a in stops) + '</radialGradient>'
def lg(i, stops, extra=' x2="0" y2="1"'): return f'<linearGradient id="{i}"{extra}>' + ''.join(f'<stop offset="{o}" stop-color="{c}"{op(a)}/>' for o, c, a in stops) + '</linearGradient>'
defs = (lg('sky', [(0, '#060A22', 1), (.45, '#141A48', 1), (.75, '#33306A', 1), (1, '#5A3E70', 1)]) +
  rg('mw', [(0, '#C8B4FF', .42), (.5, '#7C78D8', .2), (1, '#5A6AD0', 0)], ' gradientUnits="userSpaceOnUse" cx="0" cy="0" r="200"') +
  lg('far', [(0, '#4A4A86', 1), (1, '#2A2C5C', 1)]) + lg('near', [(0, '#1D2148', 1), (1, '#121530', 1)]) +
  rg('glow', [(0, '#FFB45A', .75), (.35, '#FF8A3A', .34), (1, '#FF6A2A', 0)]) +
  rg('gr', [(0, '#E08A48', .9), (.4, '#7A4428', .6), (1, '#1A1420', 0)]) +
  lg('f1', [(0, '#FF4A1E', 0), (.3, '#FF5A22', .75), (1, '#FF8A2A', .9)]) +
  lg('f2', [(0, '#FF8A2A', .1), (.35, '#FF9A30', .9), (1, '#FFC04A', .95)]) +
  lg('f3', [(0, '#FFD060', .2), (.4, '#FFE58A', .95), (1, '#FFF6D8', 1)]) +
  lg('tent', [(0, '#E8863A', 1), (1, '#FFC870', 1)]) + lg('tl', [(0, '#7A3E30', 1), (1, '#B8603A', 1)]))
o = ['<svg viewBox="0 0 800 480"><defs>' + defs + '</defs><rect width="800" height="340" fill="url(#sky)"/>']
# 天の川。淡い雲と、帯に沿って濃くなる星くず
a = math.radians(-32)
for u, v, kx, ky in ((-300, 6, 1, .24), (-120, -8, 1.1, .36), (70, 8, 1, .3), (250, -4, 1.1, .34), (0, 0, 2.2, .2)):
    o.append(f'<circle r="200" fill="url(#mw)" transform="translate({430+u*math.cos(a)-v*math.sin(a):.0f} {130+u*math.sin(a)+v*math.cos(a):.0f})rotate(-32)scale({kx} {ky})"/>')
def star(m, band):
    d = ''
    while m:
        if band:
            u, v = random.uniform(-420, 420), random.gauss(0, 24); a = math.radians(-32); x, y = 430 + u * math.cos(a) - v * math.sin(a), 130 + u * math.sin(a) + v * math.cos(a)
        else: x, y = random.uniform(0, 800), random.uniform(0, 250)
        if 0 < x < 800 and 0 < y < 262: d += f'M{x:.0f} {y:.0f}h.1'; m -= 1
    return d
o.append(f'<g stroke="#E6E4FF" stroke-linecap="round"><path d="{star(84, 1)}" stroke-width="1.5" opacity=".6"/><path d="{star(28, 0)}" stroke-width="1.8" opacity=".7"/>')
for w, t in ((2.6, 5), (3.2, 7.4)): o.append(f'<path d="{star(13, 0)}" stroke-width="{w}"><animate attributeName="opacity" values="1;.35;1" dur="{t}s"{RC}</path>')
o.append('</g>')
o.append(f'<g opacity="0"><animateTransform attributeName="transform" type="translate" values="150 40;150 40;290 96;290 96" keyTimes="0;.5;.56;1" dur="13s"{RC}<animate attributeName="opacity" values="0;0;1;0;0" keyTimes="0;.5;.52;.56;1" dur="13s"{RC}<path d="M0 0L-60-24" stroke="#FFF" stroke-width="2.4" stroke-linecap="round"/></g>')
# 山
o.append('<path d="M0 276L52 244 96 258 170 196 214 226 246 214 318 264 372 236 430 262 512 190 556 222 590 208 668 258 716 232 800 270V350H0Z" fill="url(#far)"/><path d="M170 196L148 215 164 212 174 222 186 211 198 215ZM512 190L488 211 504 208 516 220 528 209 542 212Z" fill="#B8B4E4" opacity=".7"/>')
o.append('<path d="M0 316Q90 280 180 304T360 300 560 306 800 288V380H0Z" fill="url(#near)"/>')
T = 'M0-100L7-78H4L12-56H7L17-32H10L22-6H2V0H-2V-6H-22L-10-32H-17L-7-56H-12L-4-78H-7Z'
o[0] = o[0].replace('</defs>', f'<path id="k" d="{T}"/></defs>')
o.append('<g fill="#0B0E24">' + ''.join(f'<use href="#k" transform="translate({x} {y})scale({a})"/>' for x, y, a in ((24, 394, 1.9), (76, 386, 1.35), (312, 352, .66), (338, 352, .5), (660, 358, .72), (706, 388, 1.5), (760, 398, 2.1))) + '</g>')
# 地面と、火の照り返し
o.append('<path d="M0 372Q200 348 420 356T800 366V480H0Z" fill="#0E0E1E"/>')
o.append(f'<g><ellipse cx="{FX}" cy="{FY+6}" rx="330" ry="62" fill="url(#gr)"/><circle cx="{FX}" cy="{FY-50}" r="200" fill="url(#glow)" opacity=".6"/><animate attributeName="opacity" values=".85;1;.8;.96;.85" dur="2.3s"{RC}</g>')
# 中に明かりのあるテント
o.append(f'<path d="M186 296L92 418H246Z" fill="url(#tent)"><animate attributeName="fill-opacity" values=".9;1;.9" dur="6s"{RC}</path><path d="M186 296L246 418 306 404Z" fill="url(#tl)"/><path d="M186 296L246 418 150 418Z" fill="#FFE0A0" opacity=".55"/><path d="M186 296L178 418M92 418L186 296 306 404" stroke="#5A2A22" stroke-width="2.5" fill="none"/>')
# 丸太に座って、カップを持つ人
o.append('<rect x="572" y="416" width="106" height="22" rx="11" fill="#2A1A18"/><path d="M580 420H668" stroke="#B8683C" stroke-width="2.5" stroke-linecap="round" opacity=".6"/><ellipse cx="580" cy="427" rx="8" ry="11" fill="#A86A40"/>')
o.append('<path d="M640 420C648 388 644 352 624 344C606 340 596 356 594 374L590 392C570 388 556 394 552 404L546 438H562L570 414 602 420Z" fill="#171228"/><circle cx="614" cy="326" r="17" fill="#171228"/><path d="M599 320Q602 306 616 305 632 306 633 322Q618 314 599 320Z" fill="#4A2A3C"/>')
o.append('<path d="M598 335Q595 327 599 319M611 347Q598 354 595 374L590 391Q570 388 558 396 552 400 547 436M594 372L572 366" stroke="#FFAE66" stroke-width="3" fill="none" stroke-linecap="round" stroke-linejoin="round"/><path d="M562 356H575V369Q575 372 572 372H565Q562 372 562 369Z" fill="#FFD9A0"/>')
# 薪
o.append(f'<ellipse cx="{FX}" cy="{FY+6}" rx="64" ry="15" fill="#FF7A2A" opacity=".55"/><g stroke-linecap="round" stroke-width="15"><path d="M{FX-54} {FY+8}L{FX+34} {FY-14}" stroke="#4A261C"/><path d="M{FX+54} {FY+8}L{FX-34} {FY-14}" stroke="#5E3020"/></g><path d="M{FX-50} {FY+3}L{FX+20} {FY-14}M{FX+50} {FY+3}L{FX-14} {FY-12}" stroke="#FF9A4A" stroke-width="3" stroke-linecap="round" opacity=".8"/>')
# 炎。根元を固定して、伸び縮みとゆがみを別の速さで
def tongue(x, h, w, g, d1, d2, sk):
    p = f'M0 0C{-w} {-h*.08:.0f} {-w*1.05:.0f} {-h*.38:.0f} {-w*.45:.0f} {-h*.6:.0f}C{-w*.1:.0f} {-h*.74:.0f} {-w*.05:.0f} {-h*.88:.0f} {w*.12:.0f} {-h}C{w*.2:.0f} {-h*.8:.0f} {w*.95:.0f} {-h*.62:.0f} {w} {-h*.3:.0f}C{w*1.02:.0f} {-h*.1:.0f} {w*.5:.0f} 0 0 0Z'
    return f'<g transform="translate({FX+x} {FY})"><g><animateTransform attributeName="transform" type="skewX" values="{sk};{-sk};{sk*.5:g};{-sk*.7:g};{sk}" dur="{d1}s"{RC}<path d="{p}" fill="url(#{g})"><animateTransform attributeName="transform" type="scale" values="1 1;.92 1.14;1.05 .86;.95 1.06;1 1" dur="{d2}s"{RC}</path></g></g>'
o += [tongue(-22, 104, 27, 'f1', 2.9, 1.7, 9), tongue(24, 92, 26, 'f1', 2.5, 1.5, -10), tongue(0, 150, 38, 'f1', 3.3, 1.9, 7), tongue(-9, 100, 25, 'f2', 2.3, 1.4, -8), tongue(12, 82, 21, 'f2', 2.7, 1.2, 9), tongue(0, 56, 16, 'f3', 1.9, 1.1, 6)]
# 石
o.append('<g fill="#2C2230">' + ''.join(f'<ellipse cx="{FX+x}" cy="{FY+y}" rx="{a}" ry="{b}"/>' for x, y, a, b in ((-76, 8, 17, 11), (76, 8, 17, 11), (-54, 20, 19, 11), (54, 20, 19, 11), (-20, 26, 20, 11), (20, 26, 19, 11))) + '</g>' + f'<path d="M{FX-70} {FY}q8 2 10 7M{FX+70} {FY}q-8 2-10 7M{FX-60} {FY+11}q14-2 22 5M{FX+60} {FY+11}q-14-2-22 5M{FX-30} {FY+17}q12-3 22 0M{FX+30} {FY+17}q-12-3-22 0" stroke="#FFB070" stroke-width="3" fill="none" stroke-linecap="round" opacity=".85"/>')
# 火の粉
for i in range(5):
    x = random.randint(-20, 20); dx = [random.randint(-34, 34) for _ in range(3)]; d = random.choice((3.4, 4.1, 4.7, 5.3)); t = round(random.uniform(0, d), 1); h = random.randint(190, 310)
    o.append(f'<circle r="{random.choice((1.8, 2.2, 2.7))}" fill="#FFC46A"><animateTransform attributeName="transform" type="translate" values="{FX+x} 370;{FX+dx[0]} {370-h//3};{FX+dx[1]} {370-2*h//3};{FX+dx[2]} {370-h}" dur="{d}s" begin="-{t}s"{RC}<animate attributeName="opacity" values="0;1;.8;0" dur="{d}s" begin="-{t}s"{RC}</circle>')
s = ''.join(o).replace(' stroke-linecap="round" stroke-linejoin="round"', ' stroke-linecap="round"').replace('"0.', '".') + '</svg>\n'; open('pieces/campfire/p1.svg', 'w', encoding='utf-8', newline='\n').write(s); print(len(s))
