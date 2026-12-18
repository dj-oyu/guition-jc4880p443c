// らくがき帳: 鉛筆で描く → クレヨンで塗る → 水彩がにじむ → 指でこする → 絵が動き出す → 新しい紙。1 周 44 秒。node gen/sketchbook.mjs
import fs from 'node:fs'
const T = 44, f = (x, n = 1) => +(+x).toFixed(n), k = t => f(t / T, 4), TAU = Math.PI * 2
let s = 11; const rnd = (a, b) => { s = (s * 16807) % 2147483647; return a + s / 2147483647 * (b - a) }
// 1 周の中の時刻で書く: [[秒, 値], …]
const tl = (a, p, x = '') => { const q = p[0][0] > 0 ? [[0, p[0][1]], ...p] : p, e = q.at(-1)[0] < T ? [...q, [T, q.at(-1)[1]]] : q; return (a === 'translate' || a === 'scale' || a === 'rotate' ? `<animateTransform attributeName="transform" type="${a}"` : `<animate attributeName="${a}"`) + ` values="${e.map(v => v[1]).join(';')}" keyTimes="${e.map(v => k(v[0])).join(';')}" dur="${T}s" repeatCount="indefinite"${x}/>` }
const OUT = 43.2   // この時までに新しい紙が絵を覆う。隠れてから消す
const on = (t, v = 1, fade = .02) => tl('opacity', [[t, 0], [t + fade, v], [OUT, v], [OUT + .02, 0]])

// 線。曲線を点に直し、長さに合わせて時間を割り振る。鉛筆の先は同じ点の上を動く
function pts(d) {   // M L C Q（絶対座標）だけ
  const n = d.match(/[MLCQZ]|-?[\d.]+/g), o = []; let i = 0, c, x = 0, y = 0, sx, sy; const g = () => +n[i++]
  while (i < n.length) { if (/[A-Z]/.test(n[i])) c = n[i++]
    if (c === 'M' || c === 'L') { x = g(); y = g(); if (c === 'M') { sx = x; sy = y } o.push([x, y]) }
    else if (c === 'Z') { x = sx; y = sy; o.push([x, y]) }
    else { const p = c === 'C' ? [[x, y], [g(), g()], [g(), g()], [g(), g()]] : (() => { const q = [g(), g()], e = [g(), g()]; return [[x, y], [x + (q[0] - x) * 2 / 3, y + (q[1] - y) * 2 / 3], [e[0] + (q[0] - e[0]) * 2 / 3, e[1] + (q[1] - e[1]) * 2 / 3], e] })(); for (let t = 1; t <= 8; t++) { const a = t / 8, b = 1 - a; o.push([0, 1].map(j => b ** 3 * p[0][j] + 3 * b * b * a * p[1][j] + 3 * b * a * a * p[2][j] + a ** 3 * p[3][j])) } [x, y] = p[3] } }
  return o
}
const len = p => p.slice(1).reduce((a, q, i) => a + Math.hypot(q[0] - p[i][0], q[1] - p[i][1]), 0)
function thin(p, n) { p = [...p]; while (p.length > n) { let m = 1, w = 1e9; for (let i = 1; i < p.length - 1; i++) { const [a, b, c] = [p[i - 1], p[i], p[i + 1]], q = Math.abs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])); if (q < w) { w = q; m = i } } p.splice(m, 1) } return p }   // 形がいちばん変わらない点から抜く
const reveal = (d, a, b, x) => `<path d="${d}" pathLength="1" stroke-dasharray="1 3" stroke-dashoffset="1.002"${x ?? ''}>${tl('stroke-dashoffset', [[a, 1.002], [b, 0], [OUT, 0], [OUT + .02, 1.002]])}</path>`
// 持ち手（鉛筆やクレヨン）。strokes: [[点の列, 始まり, 終わり], …]。1 つで 4 画まで（動きの値は 12 個まで）なので、続きは prev（前の画）から引きつぐ
const OFF = [840, 520]
function hand(strokes, art, prev, last = true) {
  const from = prev ? prev[0].at(-1) : OFF, to = last ? OFF : strokes.at(-1)[0].at(-1)
  const P = [from], key = []; let L = 0; const cum = []
  for (const [p, a, b] of strokes) { const q = thin(p, Math.floor(56 / strokes.length)); L += Math.hypot(q[0][0] - P.at(-1)[0], q[0][1] - P.at(-1)[1]); cum.push([a, L]); P.push(q[0]); for (let i = 1; i < q.length; i++) { L += Math.hypot(q[i][0] - q[i - 1][0], q[i][1] - q[i - 1][1]); P.push(q[i]) } cum.push([b, L]) }
  L += Math.hypot(to[0] - P.at(-1)[0], to[1] - P.at(-1)[1]); P.push(to); const t0 = prev ? prev[2] : strokes[0][1] - .5, t1 = last ? strokes.at(-1)[2] + .5 : strokes.at(-1)[2]
  const K = [[0, 0], [t0, 0], ...cum, [t1, L], [T, L]].filter((v, i, a) => !i || v[0] > a[i - 1][0])
  if (K.length > 12 || P.length > 64) throw new Error(`持ち手の点が多い ${K.length} ${P.length}`)
  return `<g>${`<animateMotion path="M${P.map(v => f(v[0]) + ' ' + f(v[1])).join('L')}" calcMode="linear" keyPoints="${K.map(v => f(v[1] / L, 4)).join(';')}" keyTimes="${K.map(v => k(v[0])).join(';')}" dur="${T}s" repeatCount="indefinite"/>`}${tl('opacity', [[t0 - .01, 0], [t0, 1], [t1, 1], [t1 + .01, 0]])}${art}</g>`
}
const pencil = `<g transform="rotate(38)"><path d="M6 6L14 -2L120 -2L120 16L14 16Z" fill="#000" opacity=".16"/><path d="M0 0L20 -9V9Z" fill="#E8C79A"/><path d="M0 0L7 -3.2V3.2Z" fill="#3A3A42"/><rect x="20" y="-9" width="130" height="18" fill="#F2B632"/><rect x="20" y="-9" width="130" height="5" fill="#FFD66E"/><rect x="20" y="4" width="130" height="5" fill="#C98A1C"/><rect x="150" y="-9" width="14" height="18" fill="#B9C0CC"/><rect x="164" y="-9" width="18" height="18" rx="4" fill="#F08A98"/></g>`
const crayon = (c, d) => `<g transform="rotate(44)"><path d="M8 8L18 -4L104 -4L104 18L18 18Z" fill="#000" opacity=".16"/><path d="M0 -3Q0 -5 4 -6L18 -9V9L4 6Q0 5 0 3Z" fill="${c}"/><rect x="18" y="-11" width="88" height="22" rx="2" fill="${c}"/><rect x="30" y="-11" width="64" height="22" fill="${d}"/><path d="M30 -5H94M30 5H94" stroke="${c}" stroke-width="2"/></g>`
const finger = `<g transform="rotate(40)"><path d="M0 0C-2 -14 14 -20 30 -19L190 -22V24L30 19C14 20 -1 14 0 0Z" fill="#F2BE9C" stroke="#B9785A" stroke-width="2"/><path d="M4 -5C6 -13 16 -14 24 -13V2C14 3 6 2 4 -5Z" fill="#FBDCC8"/><path d="M58 -9Q62 0 58 9M66 -8Q69 0 66 8" stroke="#C98A6C" stroke-width="1.6" fill="none"/></g>`

// 下描きの線
const L = {   // 名前: [d, 始まり, 終わり]
  hill: ['M76 372C150 330 230 322 320 334C430 350 520 366 640 340C670 333 700 330 724 332', 1.2, 2.5],
  sun: ['M190 112C190 88 170 74 148 76C124 78 110 96 112 118C114 142 134 154 156 151C176 148 190 132 190 108', 2.9, 3.8],
  head: ['M306 206C304 184 314 176 334 175L430 172C452 171 460 180 461 200L463 252C464 272 454 280 434 281L336 284C316 285 308 276 308 258L306 202', 4.2, 5.9],
  eyeL: ['M352 226C352 218 342 218 342 227C342 237 353 237 352 225', 6.2, 6.6],
  eyeR: ['M428 224C428 216 418 216 418 225C418 235 429 235 428 223', 6.8, 7.2],
  mouth: ['M366 246C376 260 396 259 404 245', 7.4, 7.8],
  ant: ['M384 173L383 150C372 146 374 132 385 133C397 134 396 149 383 150', 8.1, 8.7],
  body: ['M344 284L338 340C338 350 344 352 354 352L418 350C428 350 432 346 430 336L422 282', 9.0, 10.0],
  armL: ['M342 298C322 302 310 314 304 328', 10.3, 10.7],
  armR: ['M424 298C446 296 462 282 470 262', 10.9, 11.3],
  string: ['M470 262C482 232 520 226 540 196', 11.5, 12.1],
  ball: ['M540 196C506 184 492 154 500 124C508 94 540 80 568 92C598 104 608 138 594 164C582 186 560 196 538 197', 12.3, 13.5],
  stem: ['M640 342C644 322 640 306 642 292', 14.0, 14.4],
  petal: ['M642 278C634 258 614 268 626 280C608 282 614 302 630 294C630 312 652 312 652 295C668 302 676 284 660 280C670 266 650 258 642 277', 14.6, 15.7],
  cloud: ['M232 116C222 98 244 84 258 94C266 76 296 76 302 94C320 90 330 110 316 118C300 124 250 124 230 116', 16.0, 16.9]
}
const P = Object.fromEntries(Object.entries(L).map(([n, v]) => [n, pts(v[0])]))
const ink = n => reveal(...L[n])
const strokes = Object.keys(L).map(n => [P[n], L[n][1], L[n][2]]), held = () => [0, 4, 8, 12].map(i => hand(strokes.slice(i, i + 4), pencil, strokes[i - 1], i + 4 >= strokes.length)).join('')
// クレヨンの塗り: ぎざぎざの 1 本線
const zig = (x, y, w, h, n, tilt = 10, env = () => 1) => { const o = []; for (let i = 0; i <= n; i++) { const u = i / n, e = env(u), m = y + h / 2; o.push(`${f(x + w * u + (i % 2 ? tilt : -tilt) / 2 + rnd(-2, 2))} ${f(m + (i % 2 ? -1 : 1) * h / 2 * e + rnd(-3, 3))}`) } return 'M' + o.join('L') }
const disc = u => Math.max(.28, Math.sqrt(1 - (2 * u - 1) ** 2))
const C = [
  { d: zig(116, 78, 70, 72, 15, 8, disc), a: 17.6, b: 18.9, c: '#F7B51E', l: '#FFD975', w: 7 },
  { d: zig(504, 92, 88, 100, 19, 8, disc), a: 19.5, b: 20.9, c: '#E8475C', l: '#FF97A2', w: 7.5 },
  { d: zig(88, 346, 620, 50, 39, 14, u => .55 + .45 * Math.sin(u * 9) ** 2), a: 21.5, b: 23.3, c: '#58A846', l: '#A6DB92', w: 8 }]
const wax = c => `<g opacity=".8">${reveal(c.d, c.a, c.b, ` stroke="${c.c}" stroke-width="${c.w}"`)}</g>`
// 水彩: しずくが落ちて、にじみながら広がる
const W = [[250, 160, 92, 60, '#5AB4EC', 24.0], [420, 112, 104, 46, '#4A9FE6', 24.7], [650, 176, 80, 70, '#6CC4F0', 25.4], [130, 226, 64, 54, '#7FCBEF', 26.1], [384, 228, 74, 50, '#7FD6C2', 26.8], [384, 316, 42, 32, '#F2A65A', 27.4], [642, 286, 30, 26, '#F27FB2', 27.9]]
const wash = ([x, y, a, b, c, t], i) => { const N = 9, p = Array.from({ length: N }, (_, j) => [x + a * rnd(.82, 1.14) * Math.cos(j * TAU / N), y + b * rnd(.82, 1.14) * Math.sin(j * TAU / N)]); let d = ''; p.forEach((q, j) => { const n = p[(j + 1) % N], m = [(q[0] + n[0]) / 2, (q[1] + n[1]) / 2]; d += j ? `Q${f(q[0])} ${f(q[1])} ${f(m[0])} ${f(m[1])}` : `M${f(m[0])} ${f(m[1])}` }); const z = [(p[0][0] + p[1][0]) / 2, (p[0][1] + p[1][1]) / 2]; d += `Q${f(p[0][0])} ${f(p[0][1])} ${f(z[0])} ${f(z[1])}Z`
  return `<g transform="translate(${x} ${y})"><g>${tl('scale', [[t, .08], [t + .25, .3], [t + 1.1, .72], [t + 2.6, .94], [t + 4, 1], [OUT, 1], [OUT + .02, .08]])}${tl('opacity', [[t, 0], [t + .12, .9], [t + 2.4, .6], [t + 4, .5], [OUT, .5], [OUT + .02, 0]])}<path transform="translate(${-x} ${-y})" d="${d}" fill="${c}"/></g></g>` }
const drops = W.slice(0, 4).map(([x, y, , , c, t]) => `<g>${tl('translate', [[t - .45, `${x} -30`], [t, `${x} ${y}`]], ' ')}${tl('opacity', [[t - .46, 0], [t - .45, 1], [t, 1], [t + .02, 0]])}<path d="M0 -16C6 -5 9 -1 9 5A9 9 0 0 1 -9 5C-9 -1 -6 -5 0 -16Z" fill="${c}"/></g>`).join('')
// 指でこする: ロボットの影の鉛筆の線が、こすると煙のようにぼける
const shade = zig(330, 352, 128, 18, 21, 10), SM = [31.2, 33.4], rub = 'M330 362L456 360L338 366L460 364L340 360L450 362'
const smear = `<g fill="none" stroke="#4A4A55">${reveal(shade, 29.6, 30.7, ' stroke-width="2.6"').replace('</path>', tl('opacity', [[SM[0], .95], [SM[1], .22], [OUT, .22], [OUT + .02, .95]]) + '</path>')}<g filter="url(#rub)" stroke="#3E3E4A"><path d="${shade}" stroke-width="6" opacity="0">${tl('opacity', [[SM[0], 0], [SM[1], .85], [OUT, .85], [OUT + .02, 0]])}</path></g></g>`

const seed = (a, d = '.8') => `<animate attributeName="seed" values="${[0, 1, 2, 3].map(i => a + i).join(';')}" dur="${d}s" calcMode="discrete" repeatCount="indefinite"/>`
const noise = (id, f0, sd, r) => `<feTurbulence type="fractalNoise" baseFrequency="${f0}" numOctaves="2" seed="${sd}" result="${r}">${seed(sd)}</feTurbulence>`
const defs = `<linearGradient id="wood" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#8A5A38"/><stop offset=".5" stop-color="#6E4328"/><stop offset="1" stop-color="#4C2C1A"/></linearGradient><linearGradient id="paper" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#FFFBEF"/><stop offset="1" stop-color="#F1E6CC"/></linearGradient><linearGradient id="curl" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#000" stop-opacity="0"/><stop offset="1" stop-color="#000" stop-opacity=".38"/></linearGradient>
<filter id="ds" filterUnits="userSpaceOnUse" x="0" y="0" width="800" height="480"><feDropShadow dx="5" dy="9" stdDeviation="9" flood-color="#1A0C04" flood-opacity=".6"/></filter>
<filter id="pen" filterUnits="userSpaceOnUse" x="0" y="0" width="800" height="480">${noise('', '.025', 2, 'n')}<feDisplacementMap in="SourceGraphic" in2="n" scale="7" xChannelSelector="R" yChannelSelector="G" result="a"/>${noise('', '.06', 30, 'm')}<feDisplacementMap in="SourceGraphic" in2="m" scale="9" xChannelSelector="G" yChannelSelector="R" result="b"/><feMerge><feMergeNode in="a"/><feMergeNode in="b"/></feMerge></filter>
<filter id="wax" filterUnits="userSpaceOnUse" x="0" y="0" width="800" height="480"><feTurbulence type="fractalNoise" baseFrequency=".04" numOctaves="2" seed="9" result="n">${seed(9)}</feTurbulence><feDisplacementMap in="SourceGraphic" in2="n" scale="10" xChannelSelector="R" yChannelSelector="G"/></filter>
<filter id="wet" filterUnits="userSpaceOnUse" x="0" y="0" width="800" height="480"><feGaussianBlur stdDeviation="3">${tl('stdDeviation', [[24, 3], [27, 8], [31, 13], [OUT, 13], [OUT + .02, 3]])}</feGaussianBlur></filter>
<filter id="rub" filterUnits="userSpaceOnUse" x="280" y="310" width="240" height="110"><feGaussianBlur stdDeviation="1">${tl('stdDeviation', [[SM[0], 1], [SM[1], 7], [OUT, 7], [OUT + .02, 1]])}</feGaussianBlur></filter>
<filter id="cup" x="-40%" y="-40%" width="180%" height="180%"><feGaussianBlur stdDeviation="6"/></filter>
<clipPath id="page"><rect x="62" y="34" width="676" height="412" rx="8"/></clipPath>`
// 動き出す所（34 秒から）
const G = 34.2, sway = (a, b) => [[G, a], [G + 1, b], [G + 2, a], [G + 3, b], [G + 4, a], [G + 5, b], [G + 6, a]]
const wave = tl('rotate', [[G - .6, '0 342 298'], [G, '30 342 298'], [G + .7, '62 342 298'], [G + 1.4, '28 342 298'], [G + 2.1, '62 342 298'], [G + 2.8, '28 342 298'], [G + 3.5, '62 342 298'], [G + 4.2, '28 342 298'], [G + 4.9, '62 342 298'], [G + 5.9, '0 342 298']])
const robotMove = tl('translate', sway('0 0', '0 -9')), ballMove = tl('rotate', sway('0 470 262', '9 470 262')), sunMove = tl('rotate', [[G, '0 150 114'], [OUT, '150 150 114'], [OUT + .02, '0 150 114']])
const rays = `<g>${sunMove}${on(G - .4)}<path d="${Array.from({ length: 9 }, (_, i) => { const a = i * TAU / 9, q = r => `${f(150 + r * Math.cos(a))} ${f(114 + r * Math.sin(a))}`; return `M${q(50)}L${q(68)}` }).join('')}" stroke="#F0A818" stroke-width="5"/></g>`
const blink = (x, y) => `<ellipse cx="${x}" cy="${y}" rx="3.6" ry="5" fill="#33333C" stroke="none" opacity="0">${tl('opacity', [[G - 1, 0], [G - .9, 1], [G + 1.5, 1], [G + 1.52, 0], [G + 1.7, 0], [G + 1.72, 1], [G + 5, 1], [G + 5.02, 0], [G + 5.2, 0], [G + 5.22, 1]])}</ellipse>`.replace(/;1" keyTimes/, ';1" keyTimes')
const note = (x, y, t) => `<g>${tl('translate', [[t, `${x} ${y}`], [t + 1.4, `${x - 24} ${y - 42}`], [t + 2.8, `${x - 6} ${y - 84}`]])}${tl('opacity', [[t, 0], [t + .3, 1], [t + 2.2, 1], [t + 2.8, 0]])}<path d="M0 0C-8 -4 -12 6 -4 8C2 9 4 4 3 0L4 -24L18 -20V-12" stroke="#5B5BD6" stroke-width="3"/></g>`
const ring = Array.from({ length: 15 }, (_, i) => `M${96 + i * 43.5} 52V22`).join('')
const book = `<g filter="url(#ds)"><rect x="66" y="42" width="680" height="412" rx="8" fill="#D9CBAA"/><rect x="62" y="34" width="676" height="412" rx="8" fill="url(#paper)"/></g>`
const rings = `<g fill="none" stroke-linecap="round"><path d="${Array.from({ length: 15 }, (_, i) => `M${96 + i * 43.5} 50h.1`).join('')}" stroke="#4C2C1A" stroke-width="9"/><path d="${ring}" stroke="#8E96A4" stroke-width="5"/><path d="${ring}" stroke="#E6EAF0" stroke-width="1.8"/></g>`
const desk = `<rect width="800" height="480" fill="url(#wood)"/><path d="M0 70Q200 60 420 76T800 66M0 190Q240 204 460 186T800 196M0 318Q180 306 400 322T800 312M0 430Q260 444 480 428T800 438" stroke="#3A2012" stroke-width="2" fill="none" opacity=".45"/><g filter="url(#cup)"><circle cx="792" cy="40" r="56" fill="#F3EFE8"/><circle cx="792" cy="40" r="42" fill="#4A2612"/><rect x="-12" y="388" width="60" height="84" rx="8" fill="#5E9BD8"/><rect x="-12" y="420" width="60" height="52" rx="8" fill="#F7F4EE"/></g>`
const art = `<g clip-path="url(#page)"><g filter="url(#wet)">${W.map(wash).join('')}</g><g filter="url(#wax)" fill="none" stroke-linejoin="round" stroke-linecap="butt">${wax(C[0])}${wax(C[2])}<g>${robotMove}<g>${ballMove}${wax(C[1])}</g></g>${rays}</g>${smear}<g filter="url(#pen)" fill="none" stroke="#3A3A44" stroke-width="1.9" stroke-linejoin="round" opacity=".84">${['hill', 'sun', 'cloud', 'stem', 'petal'].map(ink).join('')}<g>${robotMove}${['head', 'eyeL', 'eyeR', 'mouth', 'ant', 'body', 'armR'].map(ink).join('')}${blink(347, 227)}${blink(423, 225)}<g>${wave}${ink('armL')}</g><g>${ballMove}${ink('string')}${ink('ball')}</g></g>${note(296, 200, G + .6)}${note(286, 210, G + 3.4)}</g>${drops}</g>`
const sheet = `<g clip-path="url(#page)"><g>${tl('translate', [[41.2, '0 -440'], [42.9, '0 0'], [T - .05, '0 0'], [T - .03, '0 -440']], '')}<rect x="62" y="446" width="676" height="26" fill="url(#curl)" transform="matrix(1 0 0 -1 0 918)"/><rect x="62" y="34" width="676" height="412" fill="url(#paper)"/></g></g>`
const hands = held() + C.map(c => hand([[pts(c.d), c.a, c.b]], crayon(c.c, c.l))).join('') + hand([[pts(rub), ...SM]], finger)
fs.writeFileSync('pieces/sketchbook/p1.svg', `<svg viewBox="0 0 800 480"><defs>${defs}</defs>${desk}${book}${art}${sheet}${rings}${hands}</svg>\n`)
fs.writeFileSync('pieces/sketchbook/piece.json', JSON.stringify({ title: 'らくがき帳', about: '机の上のらくがき帳に、鉛筆、クレヨン、水彩、指のこすりの順で絵ができていき、できた絵が動き出す。最後に新しい紙が来て、初めに戻る。1 周 44 秒。', tool: 'robot_draw', seconds: 88, input: { palette: 'navy', svg: '@p1.svg' } }, null, 1) + '\n')
